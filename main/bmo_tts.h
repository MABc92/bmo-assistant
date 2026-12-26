#ifndef BMO_TTS_H
#define BMO_TTS_H

// BMO's voice: the text goes to Google Translate's voice (an unofficial service: a plain MP3 over HTTPS), the
// board plays it kSpeedUp times faster and higher. Two things make the voice start sooner:
//  * PrepareGoogle() opens the connection while the brain is still thinking;
//  * the sound starts as soon as the first part of the MP3 has arrived.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

// minimp3 (CC0). Its implementation is compiled once: application.cc defines
// MINIMP3_IMPLEMENTATION before including bmo_assistant.h.
#define MINIMP3_ONLY_MP3
#include "minimp3.h"

#include "audio_codec.h"
#include "bmo_fast.h"
#include "bmo_phrases.h"
#include "board.h"

class BmoTts {
public:
    // The voice the user chose (sample 02): 1.18 times faster and higher. make_phrases.py has the same number.
    static constexpr float kSpeedUp = 1.18f;

    // The voice is made louder on the board, the speech of Google's voice is far below full scale. 1.0 = off,
    // 2.0 was chosen by ear: with 3.0 the small speaker started to rustle.
    static constexpr float kLoudness = 2.0f;

    // Called every ~2 s while BMO speaks. Xiaozhi's audio service switches the speaker off 1 s after
    // it has seen no microphone reading for 15 s (it does not know about our playback), which cut the
    // speech in half and re-opened the codec in the middle of a sentence. A short microphone reading
    // makes it believe the audio is in use. Set by the assistant.
    static void SetKeepAlive(std::function<void()> fn) { KeepAliveFn() = std::move(fn); }

    // Speech is cut short as soon as this returns true (the red button)
    static void SetStopCheck(std::function<bool()> fn) { StopFn() = std::move(fn); }

    // Throws away a prepared connection that will not be used (e.g. the brain failed)
    static void Cancel() { GoogleSlot().Drop(); }

    // Opens the connection to Google's voice in the background (about 1 s). Call it when the recording
    // ends; Speak() or Cancel() use it up.
    static void PrepareGoogle() { GoogleSlot().Start("bmo_gvoice", 0, &BmoTts::OpenGoogle); }

    // Играет MP3 из памяти по кругу, пока should_stop() не станет true (звонок будильника).
    // Возвращает true, если проигрывание хоть раз состоялось.
    static bool PlayLoop(const uint8_t* data, size_t size, const std::function<bool()>& should_stop) {
        auto mouth = [](bool) {};
        bool played = false;
        while (!should_stop()) {
            if (!PlayStored(data, size, 0, mouth)) {
                break;
            }
            played = true;
        }
        return played;
    }

    // Beeps: `count` short beeps of the given pitch (for the timer). No network, no decoder.
    static void Beep(int count, int freq_hz, int on_ms, int off_ms) {
        auto* codec = Board::GetInstance().GetAudioCodec();
        const int rate = codec->output_sample_rate();
        codec->EnableOutput(true);
        auto put = [&](const std::vector<int16_t>& mono) {
            if (mono.empty()) {
                return;  // the codec refuses an empty write (ESP_ERR_INVALID_ARG)
            }
            std::vector<int16_t> chunk;
            if (codec->output_channels() == 2) {
                chunk.reserve(mono.size() * 2);
                for (int16_t v : mono) {
                    chunk.push_back(v);
                    chunk.push_back(v);
                }
            } else {
                chunk = mono;
            }
            if (!codec->output_enabled()) {
                codec->EnableOutput(true);
            }
            codec->OutputData(chunk);
        };
        const size_t on_samples = (size_t)rate * on_ms / 1000;
        const size_t fade = (size_t)rate / 200;  // 5 ms in and out: no clicks
        std::vector<int16_t> tone(on_samples);
        for (size_t i = 0; i < on_samples; i++) {
            double env = 1.0;
            if (i < fade) {
                env = (double)i / (double)fade;
            } else if (i + fade > on_samples) {
                env = (double)(on_samples - i) / (double)fade;
            }
            tone[i] = (int16_t)(9000.0 * env * std::sin(2.0 * M_PI * freq_hz * (double)i / rate));
        }
        std::vector<int16_t> gap((size_t)rate * off_ms / 1000, 0);
        for (int n = 0; n < count; n++) {
            put(tone);
            put(gap);
        }
    }

    // Speaks the text. mouth(true/false) is called when the voice starts and pauses.
    // A fixed phrase that is stored in the firmware (bmo_phrases.h) is played from there at once,
    // without the network. Returns false if nothing could be played (then the caller shows the text
    // only). Speech that was stopped on purpose counts as spoken.
    static bool Speak(const std::string& text, const std::function<void(bool)>& mouth) {
        for (const auto& phrase : bmo_phrases::kPhrases) {
            if (text == phrase.text) {
                ESP_LOGI(kTag, "Phrase from memory: %s", phrase.text);
                // a prepared connection stays: it may still be needed (this can be the "let me think"
                // phrase while the brain works); the caller cancels it at the end of the request
                return PlayStored(phrase.data, phrase.size, text.size(), mouth);
            }
        }
        if (Stopped()) {
            return true;
        }
        return SpeakWithGoogle(text, mouth) || Stopped();
    }

private:
    static constexpr const char* kTag = "BmoTts";
    // The decoder only gets data while at least this much more is waiting behind it, so that a
    // frame cut in half by the network is never mistaken for garbage (frames here are ~150 bytes)
    static constexpr size_t kGuard = 1600;
    static constexpr int64_t kFirstAudioLimitUs = 30LL * 1000000;  // a failed download ends the stream itself
    static constexpr size_t kTranslateMaxChars = 170;             // Google takes about 200 characters per request

    // The audio on its way from the network (or from memory) to the player
    struct Stream {
        SemaphoreHandle_t lock = xSemaphoreCreateMutex();
        std::string mp3;  // received, not yet taken by the player; guarded by lock
        std::atomic<bool> turn_end{false};
        std::atomic<int64_t> t_first_audio{0};  // when the first audio arrived
        ~Stream() {
            if (lock != nullptr) {
                vSemaphoreDelete(lock);
            }
        }
    };

    struct PlayJob {
        Stream* stream = nullptr;
        const std::function<void(bool)>* mouth = nullptr;
        size_t text_len = 0;
        int64_t t_request = 0;
        SemaphoreHandle_t done = nullptr;
        bool played = false;
        float speed = 1.0f;
    };

    // Louder, with the peaks bent down smoothly instead of cut off. The ceiling is below full scale because
    // the codec adds 3.6 dB at volume 100.
    static int16_t Louder(int16_t sample) {
        constexpr float kKnee = 12000.0f, kRoom = 21500.0f - kKnee;
        const float y = (float)sample * kLoudness;
        const float a = y < 0 ? -y : y;
        if (a <= kKnee) {
            return (int16_t)y;
        }
        const float bent = kKnee + kRoom * (a - kKnee) / (a - kKnee + kRoom);
        return (int16_t)(y < 0 ? -bent : bent);
    }

    static std::function<void()>& KeepAliveFn() {
        static std::function<void()> fn;
        return fn;
    }

    static std::function<bool()>& StopFn() {
        static std::function<bool()> fn;
        return fn;
    }
    static bool Stopped() { return StopFn() && StopFn()(); }

    // "Сейчас 18 часов" -> "%D0%A1..." (everything except letters, digits and - _ . ~)
    static std::string UrlEncode(const std::string& in) {
        static const char* hex = "0123456789ABCDEF";
        std::string out;
        for (unsigned char c : in) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                c == '.' || c == '~') {
                out.push_back((char)c);
            } else {
                out.push_back('%');
                out.push_back(hex[c >> 4]);
                out.push_back(hex[c & 15]);
            }
        }
        return out;
    }

    static size_t Utf8Length(const std::string& s) {
        size_t n = 0;
        for (unsigned char c : s) {
            if ((c & 0xC0) != 0x80) {
                n++;
            }
        }
        return n;
    }

    // Pieces of at most kTranslateMaxChars characters, cut after a sentence if possible, else between words
    static std::vector<std::string> SplitForTranslate(const std::string& text) {
        std::vector<std::string> pieces;
        std::string current;
        size_t pos = 0;
        while (pos < text.size()) {
            size_t end = text.find(' ', pos);
            if (end == std::string::npos) {
                end = text.size();
            }
            std::string word = text.substr(pos, end - pos);
            pos = end + 1;
            if (word.empty()) {
                continue;
            }
            if (!current.empty() && Utf8Length(current) + 1 + Utf8Length(word) > kTranslateMaxChars) {
                size_t cut = current.find_last_of(".!?");
                if (cut != std::string::npos && cut + 1 < current.size() && current[cut + 1] == ' ' &&
                    Utf8Length(current.substr(0, cut + 1)) >= 40) {
                    pieces.push_back(current.substr(0, cut + 1));
                    current.erase(0, cut + 2);
                } else {
                    pieces.push_back(current);
                    current.clear();
                }
            }
            current += (current.empty() ? "" : " ") + word;
        }
        if (!current.empty()) {
            pieces.push_back(current);
        }
        return pieces;
    }

    // The voice of Google Translate: one HTTPS download of an MP3 (24 kHz mono)
    static bool FetchTranslateMp3(const std::string& text, std::string& mp3) {
        int64_t t0 = esp_timer_get_time();
        auto http = Board::GetInstance().GetNetwork()->CreateHttp(0);
        http->SetHeader("User-Agent", "Mozilla/5.0");
        http->SetTimeout(10000);
        std::string url = "https://translate.google.com/translate_tts?ie=UTF-8&client=tw-ob&tl=ru&q=" + UrlEncode(text);
        if (auto opened = http->Open("GET", url); !opened) {
            ESP_LOGW(kTag, "Google voice: no connection: %s", opened.error().ToString().c_str());
            return false;
        }
        auto status = http->GetStatusCode();
        if (!status || *status != 200) {
            ESP_LOGW(kTag, "Google voice: status %d", status ? (int)*status : -1);
            return false;
        }
        mp3 = http->ReadAll();
        http->Close();
        ESP_LOGI(kTag, "TIMING Google voice: %d bytes in %d ms", (int)mp3.size(),
                 (int)((esp_timer_get_time() - t0) / 1000));
        return mp3.size() > 1000;
    }

    // A connection to Google's voice. HttpClient cannot keep one open for later (Google does not send the
    // header it waits for), so this is a TLS connection with one HTTP/1.0 request: the answer is
    // the headers, then the MP3 up to the end of the connection.
    struct GoogleLink {
        std::mutex mutex;           // guards all the fields up to `closed`
        std::string head;           // the headers, until they are complete
        bool in_body = false;
        int status = 0;
        size_t size = 0;            // MP3 bytes received
        Stream* out = nullptr;      // where the MP3 goes
        std::atomic<bool> closed{false};
        SemaphoreHandle_t closed_signal = xSemaphoreCreateBinary();
        std::unique_ptr<Tcp> tcp;
        ~GoogleLink() {
            tcp.reset();  // no callback after this
            if (closed_signal != nullptr) {
                vSemaphoreDelete(closed_signal);
            }
        }

        void OnData(const std::string& data) {
            std::lock_guard<std::mutex> guard(mutex);
            size_t from = 0;
            if (!in_body) {
                size_t had = head.size();
                head += data;
                size_t end = head.find("\r\n\r\n");
                if (end == std::string::npos) {
                    return;
                }
                in_body = true;
                from = end + 4 - had;
                size_t space = head.find(' ');
                status = space < end ? atoi(head.c_str() + space + 1) : -1;
                if (head.find("chunked") < end) {
                    status = -1;  // not what was asked for; the old way can read it
                }
            }
            if (status != 200 || out == nullptr || from >= data.size()) {
                return;
            }
            size += data.size() - from;
            xSemaphoreTake(out->lock, portMAX_DELAY);
            out->mp3.append(data, from, std::string::npos);
            if (out->t_first_audio == 0) {
                out->t_first_audio = esp_timer_get_time();
            }
            xSemaphoreGive(out->lock);
        }
    };

    static BmoEarly<GoogleLink>& GoogleSlot() {
        static BmoEarly<GoogleLink> slot;
        return slot;
    }

    static std::unique_ptr<GoogleLink> OpenGoogle() {
        int64_t t0 = esp_timer_get_time();
        auto link = std::make_unique<GoogleLink>();
        link->tcp = Board::GetInstance().GetNetwork()->CreateSsl(0);
        if (link->tcp == nullptr || link->closed_signal == nullptr) {
            return nullptr;
        }
        GoogleLink* raw = link.get();
        link->tcp->OnStream([raw](const std::string& data) { raw->OnData(data); });
        link->tcp->OnDisconnected([raw]() {
            raw->closed = true;
            xSemaphoreGive(raw->closed_signal);
        });
        if (!link->tcp->Connect("translate.google.com", 443)) {
            return nullptr;
        }
        ESP_LOGI(kTag, "Google voice connection opened in %d ms", (int)((esp_timer_get_time() - t0) / 1000));
        return link;
    }

    // Downloads the MP3 of one piece straight into the stream that is being played. True if it is complete.
    static bool StreamGooglePiece(const std::string& piece, Stream& stream) {
        int64_t t0 = esp_timer_get_time();
        const std::string request = "GET /translate_tts?ie=UTF-8&client=tw-ob&tl=ru&q=" + UrlEncode(piece) +
                                    " HTTP/1.0\r\nHost: translate.google.com\r\nUser-Agent: Mozilla/5.0\r\n"
                                    "Connection: close\r\n\r\n";
        std::unique_ptr<GoogleLink> link = GoogleSlot().Take(3000);
        const bool prepared = link != nullptr && !link->closed;
        for (int attempt = prepared ? 0 : 1; attempt < 2; attempt++) {
            if (attempt == 1) {
                link = OpenGoogle();
                if (link == nullptr) {
                    break;
                }
            }
            {
                std::lock_guard<std::mutex> guard(link->mutex);
                link->out = &stream;
            }
            size_t size = 0;
            int status = 0;
            if (link->tcp->Send(request) > 0) {
                int64_t last_progress = esp_timer_get_time();
                while (xSemaphoreTake(link->closed_signal, pdMS_TO_TICKS(200)) != pdTRUE) {
                    if (Stopped()) {
                        return false;
                    }
                    std::lock_guard<std::mutex> guard(link->mutex);
                    if (link->size != size) {
                        size = link->size;
                        last_progress = esp_timer_get_time();
                    } else if (esp_timer_get_time() - last_progress > 6000000) {
                        break;
                    }
                }
                std::lock_guard<std::mutex> guard(link->mutex);
                size = link->size;
                status = link->status;
            }
            const bool closed = link->closed;
            link.reset();
            ESP_LOGI(kTag, "TIMING Google voice: %d bytes in %d ms (%s connection, status %d)", (int)size,
                     (int)((esp_timer_get_time() - t0) / 1000), attempt == 0 ? "prepared" : "new", status);
            if (size > 0) {
                return closed && size > 1000;  // part of it may have been heard: never repeat it
            }
        }
        // the old way: a plain download
        std::string mp3;
        if (!FetchTranslateMp3(piece, mp3)) {
            return false;
        }
        xSemaphoreTake(stream.lock, portMAX_DELAY);
        stream.mp3 += mp3;
        xSemaphoreGive(stream.lock);
        return true;
    }

    // The voice starts with the first bytes of the first piece; the next piece is downloaded while the
    // previous one is being played
    static bool SpeakWithGoogle(const std::string& text, const std::function<void(bool)>& mouth) {
        Stream stream;
        PlayJob job;
        job.stream = &stream;
        job.mouth = &mouth;
        job.text_len = text.size();
        job.t_request = esp_timer_get_time();
        job.speed = kSpeedUp;
        job.done = xSemaphoreCreateBinary();
        if (stream.lock == nullptr || job.done == nullptr ||
            xTaskCreate(&BmoTts::PlayTask, "bmo_play", 24576, &job, 4, nullptr) != pdPASS) {
            ESP_LOGE(kTag, "Not enough memory for the player task");
            if (job.done != nullptr) {
                vSemaphoreDelete(job.done);
            }
            return false;
        }
        for (const std::string& piece : SplitForTranslate(text)) {
            if (Stopped() || !StreamGooglePiece(piece, stream)) {
                break;
            }
        }
        stream.turn_end = true;
        xSemaphoreTake(job.done, portMAX_DELAY);
        vSemaphoreDelete(job.done);
        return job.played;
    }

    // ---- Decode and play while the audio is still arriving ----

    // Plays an MP3 that is already in memory (a stored phrase), the same way as live speech
    static bool PlayStored(const uint8_t* data, size_t size, size_t text_len,
                           const std::function<void(bool)>& mouth) {
        Stream stream;
        if (stream.lock == nullptr) {
            return false;
        }
        stream.mp3.assign(reinterpret_cast<const char*>(data), size);
        stream.turn_end = true;
        PlayJob job;
        job.stream = &stream;
        job.mouth = &mouth;
        job.text_len = text_len;
        job.t_request = esp_timer_get_time();
        job.done = xSemaphoreCreateBinary();
        if (job.done == nullptr) {
            return false;
        }
        bool created = xTaskCreate(&BmoTts::PlayTask, "bmo_play", 24576, &job, 4, nullptr) == pdPASS;
        if (!created) {
            ESP_LOGE(kTag, "Not enough memory for the player task");
            vSemaphoreDelete(job.done);
            return false;
        }
        xSemaphoreTake(job.done, portMAX_DELAY);
        vSemaphoreDelete(job.done);
        return job.played;
    }

    static void PlayTask(void* arg) {
        auto* job = static_cast<PlayJob*>(arg);
        StreamAndPlay(*job);
        xSemaphoreGive(job->done);
        vTaskDelete(nullptr);
    }

    // Linear resampling that keeps its position between blocks; step > 1 plays faster and higher
    struct Resampler {
        double step = 1.0;
        double pos = 0.0;
        int16_t prev = 0;  // the sample before the current block

        void Feed(const int16_t* in, size_t n, std::vector<int16_t>& out) {
            if (n == 0) {
                return;
            }
            if (std::fabs(step - 1.0) < 0.001) {
                out.insert(out.end(), in, in + n);
                return;
            }
            while (true) {
                long k = (long)std::floor(pos);
                if (k + 1 > (long)n - 1) {
                    break;
                }
                double frac = pos - (double)k;
                double a = k < 0 ? (double)prev : (double)in[k];
                double b = (double)in[k + 1];
                out.push_back((int16_t)(a + (b - a) * frac));
                pos += step;
            }
            pos -= (double)n;
            prev = in[n - 1];
        }
    };

    static void StreamAndPlay(PlayJob& job) {
        Stream& s = *job.stream;
        const auto& mouth = *job.mouth;
        auto* codec = Board::GetInstance().GetAudioCodec();
        const int out_rate = codec->output_sample_rate();
        const size_t kChunk = (size_t)out_rate / 20;       // 50 ms
        const size_t kPrefill = (size_t)out_rate * 6 / 10;  // start when 0.6 s is ready
        // Open the speaker now: it takes a moment, and the voice is still being made
        codec->EnableOutput(true);
        int64_t last_keep_alive = 0;
        auto keep_alive = [&]() {
            int64_t now = esp_timer_get_time();
            if (KeepAliveFn() && now - last_keep_alive > 2000000) {
                last_keep_alive = now;
                KeepAliveFn()();
            }
        };

        auto* decoder = new mp3dec_t;
        auto* frame = new int16_t[MINIMP3_MAX_SAMPLES_PER_FRAME];
        mp3dec_init(decoder);
        mp3dec_frame_info_t info;
        Resampler resampler;
        bool have_rate = false;
        std::vector<int16_t> mono;
        std::string pending;  // MP3 bytes taken from the connection, decoded from `pos`
        size_t pos = 0;
        size_t total = 0;
        std::vector<int16_t> queue;  // decoded audio at the speaker's rate, played from `qpos`
        size_t qpos = 0;
        bool started = false;
        bool speaking = false;
        int quiet = 0;
        int64_t decode_us = 0;
        int64_t last_progress = esp_timer_get_time();
        const int64_t stall_us = (15000 + 100 * (int64_t)job.text_len) * 1000;

        // Plays n samples; the mouth follows the loudness
        auto emit = [&](const int16_t* data, size_t n) {
            double sum = 0;
            for (size_t j = 0; j < n; j++) {
                sum += (double)data[j] * data[j];
            }
            double rms = std::sqrt(sum / (double)n);
            if (rms > 400.0) {
                quiet = 0;
                if (!speaking) {
                    speaking = true;
                    mouth(true);
                }
            } else if (speaking && ++quiet >= 4) {
                speaking = false;
                mouth(false);
            }
            std::vector<int16_t> chunk;
            if (codec->output_channels() == 2) {
                chunk.reserve(n * 2);
                for (size_t j = 0; j < n; j++) {
                    const int16_t v = Louder(data[j]);
                    chunk.push_back(v);
                    chunk.push_back(v);
                }
            } else {
                chunk.reserve(n);
                for (size_t j = 0; j < n; j++) {
                    chunk.push_back(Louder(data[j]));
                }
            }
            if (!codec->output_enabled()) {
                codec->EnableOutput(true);
            }
            codec->OutputData(chunk);
        };

        while (!Stopped()) {
            keep_alive();
            if (s.lock == nullptr) {
                ESP_LOGE(kTag, "The audio buffer lock is gone, stopping the player");
                break;
            }
            // Read "finished" BEFORE taking the data: then nothing can arrive unseen after it
            bool fin = s.turn_end.load();
            bool progress = false;
            xSemaphoreTake(s.lock, portMAX_DELAY);
            if (!s.mp3.empty()) {
                pending += s.mp3;
                total += s.mp3.size();
                s.mp3.clear();
                progress = true;
            }
            xSemaphoreGive(s.lock);

            // Decode every complete frame we have
            int64_t t0 = esp_timer_get_time();
            const size_t guard = fin ? 0 : kGuard;
            // no more than 1 s ahead: a stored phrase must start before all of it is decoded
            while (pending.size() - pos > guard && queue.size() - qpos < (size_t)out_rate) {
                int samples = mp3dec_decode_frame(decoder, (const uint8_t*)pending.data() + pos,
                                                  (int)(pending.size() - pos), frame, &info);
                if (info.frame_bytes == 0) {
                    if (fin) {
                        pos = pending.size();  // trailing garbage
                    }
                    break;
                }
                pos += info.frame_bytes;
                if (samples <= 0) {
                    continue;
                }
                progress = true;
                if (!have_rate) {
                    have_rate = true;
                    resampler.step = (double)info.hz / (double)out_rate * job.speed;
                }
                if (info.channels == 2) {
                    mono.resize(samples);
                    for (int i = 0; i < samples; i++) {
                        mono[i] = (int16_t)(((int)frame[2 * i] + frame[2 * i + 1]) / 2);
                    }
                    resampler.Feed(mono.data(), (size_t)samples, queue);
                } else {
                    resampler.Feed(frame, (size_t)samples, queue);
                }
            }
            decode_us += esp_timer_get_time() - t0;
            if (pos > 8192) {
                pending.erase(0, pos);
                pos = 0;
            }

            // Play
            size_t ready = queue.size() - qpos;
            if (!started && ready > 0 && (ready >= kPrefill || fin)) {
                started = true;
                int64_t first_audio = s.t_first_audio;
                ESP_LOGI(kTag,
                         "TIMING voice first sound: %d ms after the request, %d bytes of MP3 so far "
                         "(the first audio came %d ms after it)",
                         (int)((esp_timer_get_time() - job.t_request) / 1000), (int)total,
                         first_audio != 0 ? (int)((first_audio - job.t_request) / 1000) : -1);
            }
            if (started && ready > 0 && (ready >= kChunk || fin)) {
                size_t n = std::min(kChunk, ready);
                emit(queue.data() + qpos, n);
                qpos += n;
                job.played = true;
                last_progress = esp_timer_get_time();
                if (qpos > (size_t)out_rate * 2) {
                    queue.erase(queue.begin(), queue.begin() + qpos);
                    qpos = 0;
                }
                continue;
            }

            if (fin && pos >= pending.size() && queue.size() == qpos) {
                break;
            }
            if (progress) {
                last_progress = esp_timer_get_time();
            } else {
                if (esp_timer_get_time() - last_progress > (total == 0 ? kFirstAudioLimitUs : stall_us)) {
                    ESP_LOGE(kTag, "Voice service stopped sending audio (got %d bytes)", (int)total);
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(10));
            }
        }

        if (started) {
            // a little silence at the end, so that the amplifier does not click
            std::vector<int16_t> silence(kChunk * codec->output_channels(), 0);
            codec->OutputData(silence);
            if (speaking) {
                mouth(false);
            }
        }
        ESP_LOGI(kTag, "TIMING voice: %d bytes of MP3, decoding took %d ms in total", (int)total,
                 (int)(decode_us / 1000));
        delete[] frame;
        delete decoder;
    }
};

#endif  // BMO_TTS_H
