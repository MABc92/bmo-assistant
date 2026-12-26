#ifndef BMO_FAST_H
#define BMO_FAST_H

// What makes BMO answer sooner: the slow network work is done while the person is still speaking.
//  * BmoEarly opens a connection in the background, so that it is ready when it is needed
//    (a new TLS connection takes the board 1-2 s);
//  * BmoEars sends the question to Wit.ai piece by piece during the recording.
// Both are only a head start: if anything goes wrong, the caller does the same work the old way.

#include <algorithm>
#include <cstdint>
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
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "board.h"

// A connection (T) that is opened by a short-lived task
template <typename T>
class BmoEarly {
public:
    using Opener = std::function<std::unique_ptr<T>()>;

    ~BmoEarly() { Drop(); }

    // Does nothing if a connection is already on its way
    void Start(const char* task_name, int delay_ms, Opener open) {
        if (state_ != nullptr) {
            return;
        }
        auto state = std::make_shared<State>();
        if (state->ready == nullptr) {
            return;
        }
        state->open = std::move(open);
        state->delay_ms = delay_ms;
        auto* arg = new std::shared_ptr<State>(state);
        if (xTaskCreate(&BmoEarly::Task, task_name, 8192, arg, 3, nullptr) != pdPASS) {
            ESP_LOGW("BmoFast", "No memory for %s, the connection will open later", task_name);
            delete arg;
            return;
        }
        state_ = std::move(state);
    }

    // The connection, or nullptr if there is none. One that is still being opened is waited for: it
    // has a head start before a new one.
    std::unique_ptr<T> Take(int wait_ms) {
        if (state_ == nullptr) {
            return nullptr;
        }
        std::shared_ptr<State> state = std::move(state_);
        state_ = nullptr;
        xSemaphoreTake(state->ready, pdMS_TO_TICKS(wait_ms));
        std::lock_guard<std::mutex> lock(state->mutex);
        state->dropped = true;  // if it is not ready by now, the task throws it away
        return std::move(state->connection);
    }

    // Never waits for a connection that is still being opened
    void Drop() { Take(0); }

private:
    struct State {
        std::mutex mutex;
        std::unique_ptr<T> connection;  // guarded by mutex
        bool dropped = false;           // guarded by mutex
        Opener open;
        int delay_ms = 0;
        SemaphoreHandle_t ready = xSemaphoreCreateBinary();
        ~State() {
            if (ready != nullptr) {
                vSemaphoreDelete(ready);
            }
        }
    };

    static void Task(void* arg) {
        {
            std::unique_ptr<std::shared_ptr<State>> holder(static_cast<std::shared_ptr<State>*>(arg));
            State& s = **holder;
            vTaskDelay(pdMS_TO_TICKS(s.delay_ms));
            bool wanted;
            {
                std::lock_guard<std::mutex> lock(s.mutex);
                wanted = !s.dropped;
            }
            if (wanted) {
                std::unique_ptr<T> connection = s.open();
                std::lock_guard<std::mutex> lock(s.mutex);
                if (!s.dropped) {
                    s.connection = std::move(connection);
                }
            }
            xSemaphoreGive(s.ready);
            ESP_LOGI("BmoFast", "Stack never used: %d bytes", (int)uxTaskGetStackHighWaterMark(nullptr));
        }  // everything is released before the task deletes itself
        vTaskDelete(nullptr);
    }

    std::shared_ptr<State> state_;
};

// Sends the speech to Wit.ai while it is being recorded
class BmoEars {
public:
    ~BmoEars() { Cancel(); }

    bool Started() const { return state_ != nullptr; }

    void Start(const std::string& key) {
        Cancel();
        if (refused_) {
            return;
        }
        auto state = std::make_shared<State>();
        if (state->wake == nullptr || state->done == nullptr) {
            return;
        }
        state->key = key;
        auto* arg = new std::shared_ptr<State>(state);
        if (xTaskCreate(&BmoEars::Task, "bmo_ears", 8192, arg, 4, nullptr) != pdPASS) {
            ESP_LOGW(kTag, "No memory to send the speech live, it will be sent after the recording");
            delete arg;
            return;
        }
        state_ = std::move(state);
    }

    // The next piece of the recording (16 kHz mono)
    void Feed(const int16_t* data, size_t n) {
        if (state_ == nullptr || n == 0) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            for (size_t i = 0; i < n; i++) {
                state_->peak = std::max(state_->peak, std::abs((int)data[i]));
            }
            state_->queue.insert(state_->queue.end(), data, data + n);
        }
        xSemaphoreGive(state_->wake);
    }

    // The recording is over: waits for the answer. False: send the whole recording the old way.
    // `stopped`: the person has cancelled the request, do not wait any longer.
    bool Finish(std::string& body, int wait_ms, const std::function<bool()>& stopped) {
        if (state_ == nullptr) {
            return false;
        }
        std::shared_ptr<State> state = std::move(state_);
        state_ = nullptr;
        int64_t t0 = esp_timer_get_time();
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->end = true;
        }
        xSemaphoreGive(state->wake);
        bool in_time = false;
        while (!in_time && !stopped() && esp_timer_get_time() - t0 < (int64_t)wait_ms * 1000) {
            in_time = xSemaphoreTake(state->done, pdMS_TO_TICKS(100)) == pdTRUE;
        }
        std::lock_guard<std::mutex> lock(state->mutex);
        state->cancelled = true;
        if (in_time && state->status >= 400 && state->status < 500 && state->status != 429) {
            refused_ = true;  // it would refuse the next one too: do not lose time on it until a restart
        }
        if (!in_time || state->status != 200) {
            ESP_LOGW(kTag, "Live sending failed (%s, status %d): sending the whole recording",
                     in_time ? "refused or no connection" : "no answer in time", state->status);
            return false;
        }
        body = std::move(state->body);
        ESP_LOGI(kTag, "TIMING live ears: answer %d ms after the end of the recording, gain %d",
                 (int)((esp_timer_get_time() - t0) / 1000), state->gain);
        return true;
    }

    void Cancel() {
        if (state_ == nullptr) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            state_->cancelled = true;
        }
        xSemaphoreGive(state_->wake);
        state_ = nullptr;
    }

private:
    static constexpr const char* kTag = "BmoFast";

    struct State {
        std::mutex mutex;  // guards everything below up to `key`
        std::vector<int16_t> queue;
        int peak = 1;   // the loudest sample so far
        int gain = 16;  // the microphone is quiet; it only goes down, when somebody speaks louder
        bool end = false;
        bool cancelled = false;
        int status = 0;
        std::string body;
        std::string key;
        SemaphoreHandle_t wake = xSemaphoreCreateBinary();
        SemaphoreHandle_t done = xSemaphoreCreateBinary();
        ~State() {
            if (wake != nullptr) {
                vSemaphoreDelete(wake);
            }
            if (done != nullptr) {
                vSemaphoreDelete(done);
            }
        }
    };

    static void Task(void* arg) {
        {
            std::unique_ptr<std::shared_ptr<State>> holder(static_cast<std::shared_ptr<State>*>(arg));
            State& s = **holder;
            Work(s);
            xSemaphoreGive(s.done);
            ESP_LOGI(kTag, "Stack never used (ears): %d bytes", (int)uxTaskGetStackHighWaterMark(nullptr));
        }
        vTaskDelete(nullptr);
    }

    static void Work(State& s) {
        auto http = Board::GetInstance().GetNetwork()->CreateHttp(0);
        http->SetHeader("Authorization", "Bearer " + s.key);
        http->SetHeader("Content-Type", "audio/raw;encoding=signed-integer;bits=16;rate=16000;endian=little");
        http->SetTimeout(8000);
        // no content is set, so the body is sent in pieces with Write()
        if (auto opened = http->Open("POST", "https://api.wit.ai/dictation?v=20240101"); !opened) {
            ESP_LOGW(kTag, "Wit: no connection: %s", opened.error().ToString().c_str());
            return;
        }
        std::vector<int16_t> part;
        while (true) {
            bool end;
            int gain;
            part.clear();
            {
                std::lock_guard<std::mutex> lock(s.mutex);
                if (s.cancelled) {
                    return;
                }
                size_t n = std::min(s.queue.size(), (size_t)2048);
                part.assign(s.queue.begin(), s.queue.begin() + n);
                s.queue.erase(s.queue.begin(), s.queue.begin() + n);
                s.gain = std::max(1, std::min(s.gain, 12000 / s.peak));
                gain = s.gain;
                end = s.end;
            }
            if (part.empty()) {
                if (end) {
                    break;
                }
                xSemaphoreTake(s.wake, pdMS_TO_TICKS(200));
                continue;
            }
            for (int16_t& v : part) {
                v = (int16_t)std::max(-32768, std::min(32767, v * gain));
            }
            if (!http->Write(reinterpret_cast<const char*>(part.data()), part.size() * 2)) {
                break;  // maybe it has already answered with an error: look at the status
            }
        }
        (void)http->Write("", 0);  // the end of the body
        auto status = http->GetStatusCode();
        std::string body;
        if (status && *status == 200) {
            body = http->ReadAll();
        }
        std::lock_guard<std::mutex> lock(s.mutex);
        s.status = status ? (int)*status : -1;
        if (s.status == 200 && body.empty()) {
            s.status = -1;  // the connection broke in the middle of the answer
        }
        s.body = std::move(body);
    }

    std::shared_ptr<State> state_;
    bool refused_ = false;
};

#endif  // BMO_FAST_H
