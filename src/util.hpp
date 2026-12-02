// Small helpers shared by the session files.
#pragma once
#include <Geode/Geode.hpp>
#include <Geode/ui/Notification.hpp>

#include "protocol.hpp"

#include <chrono>

namespace lc {

inline void notify(std::string const& text, geode::NotificationIcon icon = geode::NotificationIcon::Info) {
    geode::Notification::create(text, icon)->show();
}

inline cocos2d::ccColor3B colorFor(uint32_t id) {
    static cocos2d::ccColor3B const colors[] = {{255, 90, 90}, {90, 200, 255}, {120, 255, 120}, {255, 210, 80}, {220, 120, 255}};
    return colors[id % 5];
}

inline int64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// PlayLayer of the scene on screen (never a stored pointer that may have been destroyed)
inline PlayLayer* runningPlayLayer() {
    auto scene = cocos2d::CCDirector::get()->getRunningScene();
    return scene ? scene->getChildByType<PlayLayer>(0) : nullptr;
}

// The level header as key,value,key,value...: value of one key
inline std::string_view headerValue(std::string_view header, std::string_view key) {
    auto parts = split(header, ',');
    for (size_t i = 0; i + 1 < parts.size(); i += 2) if (parts[i] == key) return parts[i + 1];
    return {};
}

} // namespace lc
