#include <Geode/Geode.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include "BoundaryScanner.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using namespace geode::prelude;

namespace fwc {
    struct InputEvent {
        uint64_t frame = 0;
        bool press = true;
        bool player2 = false;
        int window = 0; // 0 means unknown; never infer a window from a click timestamp.
    };

    class Session {
    public:
        static Session& get() {
            static Session instance;
            return instance;
        }

        void beginLevel() {
            m_gameFrame = 0;
            m_events.clear();
            m_windowCounts.fill(0);
            m_unknown = 0;
            // Preallocate according to the selected performance profile so
            // normal play is less likely to trigger vector reallocations.
            auto mode = static_cast<int>(Mod::get()->getSettingValue<int64_t>("counting-speed"));
            auto reserveCount = mode >= 2 ? 262144u : (mode == 1 ? 65536u : 8192u);
            if (m_events.capacity() < reserveCount) m_events.reserve(reserveCount);
        }

        // Incremented once per PlayLayer update, so live events are indexed by
        // game updates rather than wall-clock/display-refresh timestamps.
        void advanceFrame() { ++m_gameFrame; }

        void record(bool press, bool player2) {
            if (!m_recording) return;
            m_events.push_back({m_gameFrame, press, player2, 0});
            ++m_unknown;
        }

        void setRecording(bool value) { m_recording = value; }
        bool recording() const { return m_recording; }
        void reset() {
            m_events.clear(); m_gameFrame = 0;
            m_windowCounts.fill(0); m_unknown = 0;
        }
        std::vector<InputEvent> const& events() const { return m_events; }

        bool stampLatest(int window) {
            if (window < 1 || window > 12) return false;
            for (auto it = m_events.rbegin(); it != m_events.rend(); ++it) {
                if (it->window == 0) {
                    it->window = window;
                    if (m_unknown > 0) --m_unknown;
                    ++m_windowCounts[static_cast<size_t>(window)];
                    return true;
                }
            }
            return false;
        }

        void replace(std::vector<InputEvent> events) {
            m_events = std::move(events);
            m_windowCounts.fill(0); m_unknown = 0;
            for (auto const& e : m_events) {
                if (e.window >= 1 && e.window <= 12) ++m_windowCounts[static_cast<size_t>(e.window)];
                else ++m_unknown;
            }
        }

        std::array<size_t, 13> counts() const { return m_windowCounts; }
        size_t unknown() const { return m_unknown; }

    private:
        uint64_t m_gameFrame = 0;
        std::vector<InputEvent> m_events;
        std::array<size_t, 13> m_windowCounts{};
        size_t m_unknown = 0;
        bool m_recording = true;
    };

    static std::string trim(std::string value) {
        auto first = value.find_first_not_of(" \t\r\n\"");
        if (first == std::string::npos) return {};
        auto last = value.find_last_not_of(" \t\r\n\"");
        return value.substr(first, last - first + 1);
    }

    static std::vector<std::string> splitCsv(std::string const& line) {
        std::vector<std::string> fields;
        std::stringstream stream(line);
        std::string field;
        while (std::getline(stream, field, ',')) fields.push_back(trim(field));
        return fields;
    }

    static bool parseNumber(std::string const& value, double& out) {
        try {
            size_t used = 0;
            out = std::stod(value, &used);
            return used == value.size() && std::isfinite(out);
        } catch (...) { return false; }
    }

    // NaNDL-style JSON import. A JSON replay entry must carry a measured
    // frameWindow; missing values stay unknown rather than being guessed.
    static geode::Result<std::vector<InputEvent>> importJson(std::string const& fullPath) {
        std::ifstream file(fullPath, std::ios::binary);
        if (!file) return Err("Cannot open " + fullPath);
        std::string contents((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        auto parsed = matjson::parse(contents);
        if (parsed.isErr()) return Err("Invalid JSON file.");
        auto root = parsed.unwrap();
        if (!root.contains("frameWindows") || !root["frameWindows"].isArray())
            return Err("JSON must contain a frameWindows array.");
        auto array = root["frameWindows"].asArray().unwrap();
        std::vector<InputEvent> imported;
        imported.reserve(std::min<size_t>(array.size(), 500000));
        for (auto const& item : array) {
            double frame = item["timePosition"].asDouble().unwrapOr(-1.0);
            double window = item["frameWindow"].asDouble().unwrapOr(0.0);
            bool player2 = item["isPlayer2"].asBool().unwrapOr(false);
            if (!std::isfinite(frame) || frame < 0.0 || !std::isfinite(window) ||
                window < 0.0 || window > 12.0 || std::floor(window) != window)
                return Err("JSON contains an invalid frame or frameWindow value.");
            imported.push_back({static_cast<uint64_t>(std::llround(frame)), true, player2, static_cast<int>(window)});
            if (imported.size() > 500000) return Err("JSON exceeds the 500,000-event safety limit.");
        }
        if (imported.empty()) return Err("No frameWindows entries found.");
        return Ok(std::move(imported));
    }

    // CSV interchange format:
    // frame,window,action,player2
    // 120,3,press,0
    // A timing-only CSV may instead use time_ms,button,action; its windows stay unknown.
    static geode::Result<std::vector<InputEvent>> importCsv(std::string const& fileName) {
        if (fileName.empty()) return Err("Set Macro CSV in the mod settings first.");
        auto fullPath = Mod::get()->getSaveDir().string() + "/" + fileName;
        std::ifstream file(fullPath);
        if (!file) return Err("Cannot open " + fullPath + ". Put the CSV in this mod's save folder.");

        std::vector<InputEvent> imported;
        std::string line;
        bool firstLine = true;
        int frameCol = 0, timeCol = -1, windowCol = 1, actionCol = 2, player2Col = 3;
        bool hasHeader = false;

        while (std::getline(file, line)) {
            if (line.empty() || line[0] == '#') continue;
            auto fields = splitCsv(line);
            if (fields.size() < 2) continue;

            if (firstLine) {
                firstLine = false;
                for (auto& field : fields) {
                    std::transform(field.begin(), field.end(), field.begin(),
                        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                }
                if (fields[0] == "frame" || fields[0] == "time_ms") {
                    hasHeader = true;
                    frameCol = fields[0] == "frame" ? 0 : -1;
                    timeCol = fields[0] == "time_ms" ? 0 : -1;
                    windowCol = -1; actionCol = -1; player2Col = -1;
                    for (size_t i = 0; i < fields.size(); ++i) {
                        if (fields[i] == "window" || fields[i] == "frame_window") windowCol = static_cast<int>(i);
                        if (fields[i] == "action") actionCol = static_cast<int>(i);
                        if (fields[i] == "player2") player2Col = static_cast<int>(i);
                    }
                    continue;
                }
            }

            auto get = [&](int col) -> std::string {
                return col >= 0 && static_cast<size_t>(col) < fields.size() ? fields[static_cast<size_t>(col)] : std::string{};
            };
            double coordinate = 0.0;
            if (!parseNumber(get(frameCol >= 0 ? frameCol : timeCol), coordinate) || coordinate < 0.0)
                return Err("Invalid frame/time value in CSV.");
            uint64_t tick = static_cast<uint64_t>(std::llround(timeCol >= 0 ? coordinate * 240.0 / 1000.0 : coordinate));

            double windowValue = 0.0;
            if (windowCol >= 0 && !get(windowCol).empty() && !parseNumber(get(windowCol), windowValue))
                return Err("Invalid window value in CSV.");
            if (windowValue < 0.0 || windowValue > 12.0 || std::floor(windowValue) != windowValue)
                return Err("Window must be 0 (unknown) or a whole number from 1 to 12.");

            auto action = get(actionCol);
            std::transform(action.begin(), action.end(), action.begin(),
                [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            bool press = action.empty() || action == "press" || action == "down" || action == "1";
            if (!action.empty() && action != "press" && action != "down" && action != "1" &&
                action != "release" && action != "up" && action != "0")
                return Err("Action must be press/release (or down/up).");
            bool p2 = get(player2Col) == "1" || get(player2Col) == "true";
            imported.push_back({tick, press, p2, static_cast<int>(windowValue)});
            if (imported.size() > 500000) return Err("CSV exceeds the 500,000-event safety limit.");
        }
        if (imported.empty()) return Err("No valid events found in the CSV.");
        std::stable_sort(imported.begin(), imported.end(),
            [](InputEvent const& a, InputEvent const& b) { return a.frame < b.frame; });
        (void)hasHeader;
        return Ok(std::move(imported));
    }

    static geode::Result<std::vector<BoundarySample>> importBoundaryCsv(std::string const& fileName) {
        if (fileName.empty()) return Err("Set Boundary Trial CSV in the mod settings first.");
        auto fullPath = Mod::get()->getSaveDir().string() + "/" + fileName;
        std::ifstream file(fullPath);
        if (!file) return Err("Cannot open " + fullPath + ". Put the trial CSV in this mod's save folder.");

        std::vector<BoundarySample> samples;
        std::string line;
        bool firstLine = true;
        int offsetCol = 0, acceptedCol = 1, player2Col = 2;
        while (std::getline(file, line)) {
            if (line.empty() || line[0] == '#') continue;
            auto fields = splitCsv(line);
            if (fields.size() < 2) continue;
            if (firstLine) {
                firstLine = false;
                for (auto& field : fields) {
                    std::transform(field.begin(), field.end(), field.begin(),
                        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                }
                if (fields[0] == "offset_frames" || fields[0] == "offset") {
                    offsetCol = 0; acceptedCol = -1; player2Col = -1;
                    for (size_t i = 0; i < fields.size(); ++i) {
                        if (fields[i] == "accepted" || fields[i] == "result") acceptedCol = static_cast<int>(i);
                        if (fields[i] == "player2") player2Col = static_cast<int>(i);
                    }
                    if (acceptedCol < 0) return Err("Boundary CSV needs an accepted column.");
                    continue;
                }
            }
            auto get = [&](int col) -> std::string {
                return col >= 0 && static_cast<size_t>(col) < fields.size() ? fields[static_cast<size_t>(col)] : std::string{};
            };
            double offsetValue = 0.0;
            if (!parseNumber(get(offsetCol), offsetValue) || std::floor(offsetValue) != offsetValue ||
                offsetValue < -10000.0 || offsetValue > 10000.0)
                return Err("offset_frames must be a whole number between -10000 and 10000.");
            auto outcome = get(acceptedCol);
            std::transform(outcome.begin(), outcome.end(), outcome.begin(),
                [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            bool accepted = outcome == "1" || outcome == "true" || outcome == "yes" ||
                outcome == "success" || outcome == "accepted";
            bool rejected = outcome == "0" || outcome == "false" || outcome == "no" ||
                outcome == "fail" || outcome == "rejected";
            if (!accepted && !rejected) return Err("accepted must be 1/0, true/false, yes/no, success/fail, or accepted/rejected.");
            auto p2 = get(player2Col);
            bool player2 = p2 == "1" || p2 == "true" || p2 == "yes";
            samples.push_back({static_cast<int>(offsetValue), accepted, player2});
            if (samples.size() > 100000) return Err("Boundary CSV exceeds the 100,000-trial safety limit.");
        }
        if (samples.empty()) return Err("No boundary trials found in the CSV.");
        return Ok(std::move(samples));
    }

    static std::string scanBoundaryCsv() {
        auto file = Mod::get()->getSettingValue<std::string>("boundary-file");
        auto imported = importBoundaryCsv(file);
        if (imported.isErr()) return imported.unwrapErr();
        auto const& samples = imported.unwrap();
        auto p1 = analyzeBoundarySamples(samples, false);
        auto p2 = analyzeBoundarySamples(samples, true);
        std::ostringstream out;
        out << "PHYSICS WINDOW SCAN\n\n";
        out << "Trials loaded: " << samples.size() << "\n\n";
        out << formatBoundaryResult(p1, "PLAYER 1");
        bool hasP2 = std::any_of(samples.begin(), samples.end(), [](BoundarySample const& s) { return s.player2; });
        if (hasP2) out << formatBoundaryResult(p2, "PLAYER 2");
        out << "\nNote: outcomes are supplied by your trial CSV. This scanner brackets measured accepted/rejected offsets; it does not simulate GD physics or auto-label a trial.\n";
        return out.str();
    }

    static std::string makeStatsText() {
        auto counts = Session::get().counts();
        auto const& events = Session::get().events();
        std::ostringstream out;
        out << "FRAME WINDOW COUNTS\n\n";
        for (int i = 1; i <= 12; ++i) out << i << ": " << counts[static_cast<size_t>(i)] << (i % 3 == 0 ? "\n" : "     ");
        out << "\nTOTAL INPUTS: " << events.size();
        out << "\nUNKNOWN WINDOWS: " << Session::get().unknown();
        out << "\n\nWindows are never guessed from click timestamps.";
        return out.str();
    }
}

class FrameWindowPopup final : public Popup {
protected:
    bool init() {
        if (!Popup::init(330.f, 290.f)) return false;
        this->setTitle("Frame Window Counter");
        auto size = m_mainLayer->getContentSize();

        auto subtitle = CCLabelBMFont::create("LIVE CAPTURE  |  MACRO ANALYSIS  |  PERFORMANCE", "goldFont.fnt");
        subtitle->setScale(0.38f);
        subtitle->setColor({190, 205, 225});
        subtitle->setPosition({size.width / 2.f, size.height - 38.f});
        m_mainLayer->addChild(subtitle);

        auto status = fmt::format("{}  |  {} recorded  |  {} unknown",
            fwc::Session::get().recording() ? "CAPTURE ON" : "CAPTURE OFF",
            fwc::Session::get().events().size(), fwc::Session::get().unknown());
        auto statusLabel = CCLabelBMFont::create(status.c_str(), "bigFont.fnt");
        statusLabel->setScale(0.38f);
        statusLabel->setColor({170, 220, 190});
        statusLabel->setPosition({size.width / 2.f, size.height - 65.f});
        m_mainLayer->addChild(statusLabel);

        auto menu = CCMenu::create();
        menu->setPosition({size.width / 2.f, size.height / 2.f - 12.f});
        m_mainLayer->addChild(menu);

        auto addButton = [&](char const* text, char const* frame, SEL_MenuHandler handler, float x, float y) {
            auto item = CCMenuItemSpriteExtra::create(
                ButtonSprite::create(text, 112, true, "goldFont.fnt", frame, 30.f, 0.7f),
                this, handler);
            item->setPosition({x, y});
            menu->addChild(item);
        };
        addButton("Capture ON/OFF", "GJ_button_01.png", menu_selector(FrameWindowPopup::onToggle), -83.f, 72.f);
        addButton("Import Macro", "GJ_button_02.png", menu_selector(FrameWindowPopup::onImport), 83.f, 72.f);
        addButton("Stamp Latest", "GJ_button_03.png", menu_selector(FrameWindowPopup::onStamp), -83.f, 24.f);
        addButton("Statistics", "GJ_button_04.png", menu_selector(FrameWindowPopup::onStats), 83.f, 24.f);
        addButton("Scan Boundaries", "GJ_button_05.png", menu_selector(FrameWindowPopup::onScan), -83.f, -24.f);
        addButton("Reset Data", "GJ_button_06.png", menu_selector(FrameWindowPopup::onReset), 83.f, -24.f);
        addButton("Speed / Performance", "GJ_button_01.png", menu_selector(FrameWindowPopup::onPerformance), 0.f, -72.f);

        auto note = CCLabelBMFont::create("Set Counting speed in Geode mod settings", "goldFont.fnt");
        note->setScale(0.31f);
        note->setColor({155, 170, 190});
        note->setPosition({size.width / 2.f, 16.f});
        m_mainLayer->addChild(note);
        return true;
    }

    void alert(std::string const& title, std::string const& body) {
        FLAlertLayer::create(title.c_str(), body.c_str(), "OK")->show();
    }
    void onToggle(CCObject*) {
        auto& session = fwc::Session::get();
        session.setRecording(!session.recording());
        alert("Capture", session.recording() ? "Live input capture enabled." : "Live input capture paused.");
    }
    void onImport(CCObject*) {
        auto file = Mod::get()->getSettingValue<std::string>("macro-file");
        auto fullPath = Mod::get()->getSaveDir().string() + "/" + file;
        auto dot = file.find_last_of('.');
        auto extension = dot == std::string::npos ? std::string{} : file.substr(dot);
        std::transform(extension.begin(), extension.end(), extension.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        auto result = extension == ".json" ? fwc::importJson(fullPath) : fwc::importCsv(file);
        if (result.isErr()) { alert("Import failed", result.unwrapErr()); return; }
        auto events = result.unwrap();
        auto count = events.size();
        fwc::Session::get().replace(std::move(events));
        alert("Import complete", fmt::format("Imported {} input events. Events without a supplied window remain unknown.", count));
    }
    void onStamp(CCObject*) {
        auto value = static_cast<int>(Mod::get()->getSettingValue<int64_t>("manual-window"));
        if (fwc::Session::get().stampLatest(value))
            alert("Window stamped", fmt::format("Assigned FW{} to the latest unclassified input.", value));
        else alert("Nothing to stamp", "No unclassified input events are available.");
    }
    void onStats(CCObject*) { alert("Statistics", fwc::makeStatsText()); }
    void onPerformance(CCObject*) {
        auto mode = static_cast<int>(Mod::get()->getSettingValue<int64_t>("counting-speed"));
        auto name = mode >= 2 ? "TURBO" : (mode == 1 ? "FAST" : "BALANCED");
        alert("Counting Performance", fmt::format(
            "Current profile: {}\n\nChange Counting speed in Geode > Mods > Frame Window Counter settings.\n\nBALANCED: low memory preallocation.\nFAST: preallocates 65,536 events.\nTURBO: preallocates 262,144 events.\n\nAll profiles record every captured press/release. The setting reduces allocation pauses; it does not skip frames or change Geometry Dash physics.", name));
    }
    void onScan(CCObject*) { alert("Boundary Scan", fwc::scanBoundaryCsv()); }
    void onReset(CCObject*) {
        fwc::Session::get().reset();
        alert("Reset", "Recorded input events have been cleared.");
    }
public:
    static FrameWindowPopup* create() {
        auto ret = new FrameWindowPopup();
        if (ret && ret->init()) { ret->autorelease(); return ret; }
        delete ret;
        return nullptr;
    }
};

class $modify(FWC_MenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        auto menu = this->getChildByID("bottom-menu");
        if (!menu) return true;
        auto sprite = ButtonSprite::create("Frame Windows", 100, true, "goldFont.fnt", "GJ_button_01.png", 0, 0.8f);
        auto button = CCMenuItemSpriteExtra::create(sprite, this, menu_selector(FWC_MenuLayer::onFrameWindowCounter));
        button->setID("fwc-open-button");
        menu->addChild(button);
        menu->updateLayout();
        return true;
    }
    void onFrameWindowCounter(CCObject*) { FrameWindowPopup::create()->show(); }
};

namespace {
    // Keep our own scene pointer: the 2.2091 PlayLayer::get() binding can be
    // unreliable on some builds, so don't use it from the input hook.
    PlayLayer* g_fwcPlayLayer = nullptr;
}

class $modify(FWC_PlayLayer, PlayLayer) {
    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        if (!PlayLayer::init(level, useReplay, dontCreateObjects)) return false;
        g_fwcPlayLayer = this;
        fwc::Session::get().beginLevel();
        return true;
    }
    void update(float dt) {
        fwc::Session::get().advanceFrame();
        PlayLayer::update(dt);
    }
    void onQuit() {
        if (g_fwcPlayLayer == this) g_fwcPlayLayer = nullptr;
        PlayLayer::onQuit();
    }
};

class $modify(FWC_PlayerObject, PlayerObject) {
    bool pushButton(PlayerButton button) {
        auto result = PlayerObject::pushButton(button);
        auto* layer = g_fwcPlayLayer;
        bool player2 = layer && this == layer->m_player2;
        fwc::Session::get().record(true, player2);
        return result;
    }
    bool releaseButton(PlayerButton button) {
        auto result = PlayerObject::releaseButton(button);
        auto* layer = g_fwcPlayLayer;
        bool player2 = layer && this == layer->m_player2;
        fwc::Session::get().record(false, player2);
        return result;
    }
};
