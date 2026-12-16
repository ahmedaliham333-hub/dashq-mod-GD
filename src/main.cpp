#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <unordered_map>
#include <vector>
using namespace geode::prelude;

namespace ai {
    constexpr float BUCKET = 8.f;      // game units per decision
    constexpr float GAMMA = 0.999f;
    constexpr float SPEED = 4.f;       // fast learning multiplier

    struct Step { int s, a; float r; };
    std::unordered_map<int, std::array<float, 2>> q;
    std::vector<Step> run;
    bool on = false, fast = false, held = false, ended = false;
    float lastPercent = 0.f;
    int lastState = -1, attempts = 0;
    float points = 0.f, best = 0.f;
    std::filesystem::path file;

    void save() {
        if (file.empty()) return;
        auto tmp = file; tmp += ".tmp";
        {
            std::ofstream out(tmp);
            out << attempts << ' ' << points << ' ' << best << '\n';
            for (auto& [s, v] : q) out << s << ' ' << v[0] << ' ' << v[1] << '\n';
        }
        std::error_code ec;
        std::filesystem::rename(tmp, file, ec);
    }
    void load(GJGameLevel* level) {
        q.clear(); attempts = 0; points = 0; best = 0;
        int id = level->m_levelID.value();
        std::string key = id ? std::to_string(id)
            : "local-" + std::to_string(std::hash<std::string>{}(std::string(level->m_levelName)));
        file = Mod::get()->getSaveDir() / (key + ".txt");
        std::ifstream in(file);
        if (!(in >> attempts >> points >> best)) return;
        int s; float a, b;
        while (in >> s >> a >> b) q[s] = {a, b};
    }
    void newRun() { run.clear(); lastState = -1; lastPercent = 0; ended = false; }

    // end of attempt: update the Q table from the last decision back to the first
    void finish(bool won, float percent) {
        if (ended) return;
        ended = true;
        if (run.empty()) return;
        run.back().r += (percent - lastPercent) + (won ? 100.f : -100.f);
        float next = 0.f;
        for (int i = static_cast<int>(run.size()) - 1; i >= 0; --i) {
            auto& step = run[i];
            float future = 0.f;
            if (i + 1 < static_cast<int>(run.size())) {
                auto& v = q[run[i + 1].s];
                future = std::pow(GAMMA, run[i + 1].s - step.s) * std::max(v[0], v[1]);
            }
            q[step.s][step.a] = step.r + future;
            next += step.r;
        }
        attempts++;
        points += next;
        best = std::max(best, percent);
        save();
    }
}

class $modify(GJBaseGameLayer) {
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        auto pl = PlayLayer::get();
        if (ai::on && !ai::ended && pl && static_cast<GJBaseGameLayer*>(pl) == this
            && !m_isPracticeMode && !m_isPlatformer && m_player1 && !m_player1->m_isDead) {
            auto p = m_player1;
            bool flying = p->m_isShip || p->m_isBird || p->m_isDart || p->m_isSwing;
            int s = static_cast<int>(p->getPositionX() / ai::BUCKET);
            if ((flying || p->m_isOnGround) && s > ai::lastState) {
                float percent = pl->getCurrentPercent();
                if (!ai::run.empty()) ai::run.back().r += percent - ai::lastPercent;
                ai::lastPercent = percent;
                ai::lastState = s;
                auto& v = ai::q[s];
                int a = v[1] > v[0] ? 1 : 0;
                ai::run.push_back({s, a, 0.f});
                if (a != static_cast<int>(ai::held)) {
                    ai::held = a == 1;
                    this->handleButton(ai::held, 1, true);
                }
            } else if (!flying && !p->m_isOnGround && ai::held) {
                ai::held = false;
                this->handleButton(false, 1, true);
            }
        }
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
    }
};

class $modify(PlayLayer) {
    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        ai::on = false; ai::fast = false; ai::held = false;
        ai::load(level);
        ai::newRun();
        return PlayLayer::init(level, useReplay, dontCreateObjects);
    }
    void resetLevel() {
        if (ai::held) this->handleButton(false, 1, true);
        ai::held = false;
        PlayLayer::resetLevel();
        ai::newRun();
    }
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        bool test = m_isTestMode;
        if (ai::on) m_isTestMode = true;   // keep bot runs out of your records
        PlayLayer::destroyPlayer(player, object);
        m_isTestMode = test;
        if (ai::on && player->m_isDead) ai::finish(false, this->getCurrentPercent());
    }
    void levelComplete() {
        bool test = m_isTestMode;
        if (ai::on) { ai::finish(true, 100.f); m_isTestMode = true; }
        PlayLayer::levelComplete();
        m_isTestMode = test;
    }
    void onQuit() {
        ai::on = false; ai::fast = false;
        PlayLayer::onQuit();
    }
};

class $modify(AIPause, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        auto menu = CCMenu::create();
        menu->setPosition({CCDirector::get()->getWinSize().width / 2.f, 20.f});
        auto make = [&](char const* text, SEL_MenuHandler fn, float x) {
            auto sprite = ButtonSprite::create(text);
            sprite->setScale(.6f);
            auto button = CCMenuItemSpriteExtra::create(sprite, this, fn);
            button->setPosition({x, 0.f});
            menu->addChild(button);
        };
        make(ai::on ? "AI: on" : "AI: off", menu_selector(AIPause::onAI), -110.f);
        make(ai::fast ? "Fast: on" : "Fast: off", menu_selector(AIPause::onFast), 0.f);
        make("AI stats", menu_selector(AIPause::onStats), 110.f);
        this->addChild(menu, 100);
    }
    void relabel(CCObject* sender, char const* text) {
        auto button = static_cast<CCMenuItemSpriteExtra*>(sender);
        static_cast<ButtonSprite*>(button->getNormalImage())->setString(text);
    }
    void onAI(CCObject* sender) {
        ai::on = !ai::on;
        ai::ended = true;                  // learning starts on the next attempt
        this->relabel(sender, ai::on ? "AI: on" : "AI: off");
        FLAlertLayer::create("AI", "Restart the level to apply.", "OK")->show();
    }
    void onFast(CCObject* sender) {
        ai::fast = !ai::fast;
        this->relabel(sender, ai::fast ? "Fast: on" : "Fast: off");
    }
    void onStats(CCObject*) {
        auto text = fmt::format("Attempts: {}\nPoints: {:.0f}\nBest: {:.1f}%", ai::attempts, ai::points, ai::best);
        FLAlertLayer::create("AI stats", text.c_str(), "OK")->show();
    }
};

class $modify(CCScheduler) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        bool speed = ai::on && ai::fast && pl && !pl->m_isPaused;
        CCScheduler::update(speed ? dt * ai::SPEED : dt);
    }
};
