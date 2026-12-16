#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <limits>
#include <random>
#include <unordered_map>
#include <vector>
using namespace geode::prelude;

namespace ai {
    constexpr int TICKS = 6;          // physics ticks per decision (240 ticks = 1 second)
    constexpr float GAMMA = 0.999f;

    struct Step { int s, a; float r; };
    std::unordered_map<int, std::array<float, 2>> q;
    std::unordered_map<int, int> path;       // actions of the longest run so far
    std::unordered_map<int, int> experiment; // changes being tried this attempt
    std::vector<Step> run;
    std::mt19937 rng{std::random_device{}()};
    bool on = false, boost = false, held = false, ended = true, retry = false, solved = false;
    int speed = 1, lastState = -1, attempts = 0, bestState = 0, stuck = 0;
    float lastPercent = 0.f, points = 0.f, best = 0.f;
    std::filesystem::path file;

    int random(int low, int high) { return std::uniform_int_distribution<int>(low, high)(rng); }

    void save() {
        if (file.empty()) return;
        auto tmp = file; tmp += ".tmp";
        {
            std::ofstream out(tmp);
            out.precision(std::numeric_limits<float>::max_digits10);
            out << attempts << ' ' << points << ' ' << best << ' ' << bestState << ' '
                << stuck << ' ' << solved << '\n';
            for (auto& [s, v] : q) out << "q " << s << ' ' << v[0] << ' ' << v[1] << '\n';
            for (auto& [s, a] : path) out << "p " << s << ' ' << a << '\n';
            if (!out) return;
        }
        std::error_code ec;
        std::filesystem::rename(tmp, file, ec);
        if (ec) log::warn("Could not save AI progress: {}", ec.message());
    }
    void load(GJGameLevel* level) {
        q.clear(); path.clear();
        attempts = bestState = stuck = 0; points = best = 0; solved = false;
        int id = level->m_levelID.value();
        std::string key = id ? std::to_string(id)
            : "local-" + std::to_string(std::hash<std::string>{}(std::string(level->m_levelName)));
        file = Mod::get()->getSaveDir() / (key + "-v2.txt");
        std::ifstream in(file);
        if (!(in >> attempts >> points >> best >> bestState >> stuck >> solved)) return;
        char type; int s;
        while (in >> type >> s) {
            if (type == 'q') { float a, b; in >> a >> b; q[s] = {a, b}; }
            else { int a; in >> a; path[s] = a; }
        }
    }

    // pick a stretch before the furthest point and try a new press pattern there
    void plan() {
        experiment.clear();
        if (solved || attempts == 0) return;
        int reach = std::min(12 + stuck / 2, 600);
        if (random(1, 25) == 1) reach = bestState + 1;
        int start = std::max(0, bestState - random(1, std::max(1, reach)));
        int end = random(0, 3) == 0 ? bestState + 80 : std::min(bestState + 80, start + random(2, 40));
        int action = random(0, 1);
        for (int s = start; s <= end;) {
            int length = action ? random(1, 8) : random(1, 14);
            for (int i = 0; i < length && s <= end; ++i) experiment[s++] = action;
            action = 1 - action;
        }
    }
    int choose(int s) {
        if (auto e = experiment.find(s); e != experiment.end()) return e->second;
        if (auto p = path.find(s); p != path.end()) return p->second;
        auto& v = q[s];
        return v[1] > v[0] ? 1 : 0;
    }
    void newRun() {
        run.clear(); lastState = -1; lastPercent = 0; ended = !on; retry = false;
        if (on) plan();
    }
    void keepPath() {
        path.clear();
        for (auto& step : run) path[step.s] = step.a;
    }

    void finish(bool won, float percent) {
        if (ended || run.empty()) return;
        ended = true;
        float gained = percent + (won ? 100.f : -100.f);
        run.back().r += (percent - lastPercent) + (won ? 100.f : -100.f);
        for (int i = static_cast<int>(run.size()) - 1; i >= 0; --i) {
            auto& step = run[i];
            float future = 0.f;
            if (i + 1 < static_cast<int>(run.size())) {
                auto& v = q[run[i + 1].s];
                future = std::pow(GAMMA, run[i + 1].s - step.s) * std::max(v[0], v[1]);
            }
            q[step.s][step.a] = step.r + future;
        }
        if (won) { solved = true; bestState = lastState; stuck = 0; keepPath(); }
        else if (!solved && lastState >= bestState) {
            stuck = lastState > bestState ? 0 : stuck + 1;
            bestState = lastState;
            keepPath();
        } else {
            stuck++;
            if (solved && stuck > 5) solved = false;
        }
        attempts++;
        points += gained;
        best = std::max(best, percent);
        save();
    }
    void leave() {
        if (!ended && lastState > bestState) { bestState = lastState; keepPath(); }
        ended = true;
        save();
    }
}

class $modify(GJBaseGameLayer) {
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        auto pl = PlayLayer::get();
        if (ai::on && !ai::ended && pl && static_cast<GJBaseGameLayer*>(pl) == this
            && !m_isPracticeMode && !m_isPlatformer && m_player1 && !m_player1->m_isDead) {
            int s = static_cast<int>(m_gameState.m_currentProgress) / ai::TICKS;
            if (s > ai::lastState) {
                float percent = pl->getCurrentPercent();
                if (!ai::run.empty()) ai::run.back().r += percent - ai::lastPercent;
                ai::lastPercent = percent;
                ai::lastState = s;
                int a = ai::choose(s);
                ai::run.push_back({s, a, 0.f});
                if (a != static_cast<int>(ai::held)) {
                    ai::held = a == 1;
                    this->handleButton(ai::held, 1, true);
                }
            }
        }
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
    }
};

class $modify(PlayLayer) {
    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        ai::on = Mod::get()->getSavedValue<bool>("on", false);
        ai::boost = Mod::get()->getSavedValue<bool>("boost", false);
        ai::speed = std::clamp(Mod::get()->getSavedValue<int>("speed", 1), 1, 8);
        ai::held = false;
        ai::load(level);
        ai::newRun();
        if (!PlayLayer::init(level, useReplay, dontCreateObjects)) return false;
        auto text = fmt::format("AI loaded: {} attempts, best {:.1f}%", ai::attempts, ai::best);
        Notification::create(text.c_str())->show();
        return true;
    }
    void resetLevel() {
        if (ai::held) this->handleButton(false, 1, true);
        ai::held = false;
        PlayLayer::resetLevel();
        ai::newRun();
    }
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        bool test = m_isTestMode;
        if (ai::on) m_isTestMode = true;
        PlayLayer::destroyPlayer(player, object);
        m_isTestMode = test;
        if (ai::on && !ai::ended && player->m_isDead) {
            ai::finish(false, this->getCurrentPercent());
            ai::retry = ai::boost;
        }
    }
    void levelComplete() {
        bool test = m_isTestMode;
        if (ai::on) { ai::finish(true, 100.f); m_isTestMode = true; }
        PlayLayer::levelComplete();
        m_isTestMode = test;
    }
    void onQuit() {
        ai::leave();
        ai::on = false; ai::retry = false;
        PlayLayer::onQuit();
    }
};

class $modify(AIPause, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        ai::save();
        auto menu = CCMenu::create();
        menu->setPosition({CCDirector::get()->getWinSize().width / 2.f, 20.f});
        auto make = [&](std::string const& text, SEL_MenuHandler fn, float x) {
            auto sprite = ButtonSprite::create(text.c_str());
            sprite->setScale(.5f);
            auto button = CCMenuItemSpriteExtra::create(sprite, this, fn);
            button->setPosition({x, 0.f});
            menu->addChild(button);
        };
        make(ai::on ? "AI: on" : "AI: off", menu_selector(AIPause::onAI), -150.f);
        make(fmt::format("Speed: {}x", ai::speed), menu_selector(AIPause::onSpeed), -50.f);
        make(ai::boost ? "Boost: on" : "Boost: off", menu_selector(AIPause::onBoost), 50.f);
        make("Stats", menu_selector(AIPause::onStats), 150.f);
        this->addChild(menu, 100);
    }
    void relabel(CCObject* sender, std::string const& text) {
        auto button = static_cast<CCMenuItemSpriteExtra*>(sender);
        static_cast<ButtonSprite*>(button->getNormalImage())->setString(text.c_str());
    }
    void onAI(CCObject* sender) {
        ai::on = !ai::on;
        ai::ended = true;
        Mod::get()->setSavedValue("on", ai::on);
        this->relabel(sender, ai::on ? "AI: on" : "AI: off");
        FLAlertLayer::create("AI", "Restart the level to apply.", "OK")->show();
    }
    void onSpeed(CCObject* sender) {
        ai::speed = ai::speed >= 8 ? 1 : ai::speed * 2;
        Mod::get()->setSavedValue("speed", ai::speed);
        this->relabel(sender, fmt::format("Speed: {}x", ai::speed));
    }
    void onBoost(CCObject* sender) {
        ai::boost = !ai::boost;
        Mod::get()->setSavedValue("boost", ai::boost);
        this->relabel(sender, ai::boost ? "Boost: on" : "Boost: off");
    }
    void onStats(CCObject*) {
        auto text = fmt::format("Attempts: {}\nPoints: {:.0f}\nBest: {:.1f}%", ai::attempts, ai::points, ai::best);
        FLAlertLayer::create("AI stats", text.c_str(), "OK")->show();
    }
};

class $modify(CCScheduler) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        bool active = ai::on && pl && !pl->m_isPaused;
        CCScheduler::update(active ? dt * ai::speed : dt);
        if (ai::retry && PlayLayer::get()) {
            ai::retry = false;
            PlayLayer::get()->resetLevel();
        }
    }
};
