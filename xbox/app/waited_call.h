// A call run on another thread and waited for, a while at most (platform.cpp: the clipboard and the browser belong to the
// window's thread). What it runs and what it gives back are its own, never the waiting caller's: a window thread that comes to
// it after the wait is over does not touch a stack frame that is gone, and does not run what nobody waits for any more.
// Portable, for test/test_app.cpp.
#pragma once
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

namespace longshot_xbox {

// post: hands a function to the other thread. f: what to run there (it captures by value). Empty when post or f threw, or the
// wait was over first
template <class R>
std::optional<R> call_waited(const std::function<void(std::function<void()>)>& post, std::function<R()> f,
                             std::chrono::milliseconds wait) {
    struct State {
        std::mutex m;
        std::condition_variable cv;
        bool done = false, given_up = false;
        std::optional<R> result;
        std::function<R()> f;
    };
    auto s = std::make_shared<State>();
    s->f = std::move(f);
    try {
        post([s] {
            {
                std::lock_guard lk(s->m);
                if (s->given_up) return;
            }
            std::optional<R> r;
            try { r = s->f(); } catch (...) {}
            std::lock_guard lk(s->m);
            s->result = std::move(r);
            s->done = true;
            s->cv.notify_all();
        });
    } catch (...) { return std::nullopt; }
    std::unique_lock lk(s->m);
    if (!s->cv.wait_for(lk, wait, [&] { return s->done; })) {
        s->given_up = true;
        return std::nullopt;
    }
    return std::move(s->result);
}

}  // namespace longshot_xbox
