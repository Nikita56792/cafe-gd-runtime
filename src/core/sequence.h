#pragma once
#include <vector>
#include <functional>
#include <memory>

// Эмуляция Godot Signals
template<typename... Args>
class Signal {
public:
    void connect(std::function<void(Args...)> cb) {
        callbacks.push_back(cb);
    }
    
    void emit(Args... args) {
        for (auto& cb : callbacks) {
            cb(args...);
        }
    }
    
    void clear() { callbacks.clear(); }
    
private:
    std::vector<std::function<void(Args...)>> callbacks;
};

// Замена Godot "await" через цепочки вызовов
class Sequence {
public:
    using Step = std::function<bool(float dt)>; // возвращает true, если шаг завершен
    
    void then(Step step) { steps.push_back(step); }
    
    // Мгновенное действие
    void thenCall(std::function<void()> fn) {
        then([fn](float) { fn(); return true; });
    }
    
    // Ожидание определенного времени
    void thenWait(float seconds) {
        auto elapsed = std::make_shared<float>(0.0f);
        then([elapsed, seconds](float dt) {
            *elapsed += dt;
            return *elapsed >= seconds;
        });
    }
    
    // Ожидание выполнения условия (как await signal)
    void thenWaitUntil(std::function<bool()> condition) {
        then([condition](float) { return condition(); });
    }
    
    void start() {
        currentStep = 0;
        active = true;
    }
    
    void update(float dt);
    bool isActive() const { return active; }

    Signal<> finished;

private:
    std::vector<Step> steps;
    int currentStep = 0;
    bool active = false;
};
