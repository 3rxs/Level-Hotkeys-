#include <Geode/Geode.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <Geode/modify/LevelInfoLayer.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/ui/ScrollLayer.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/utils/Keyboard.hpp>

using namespace geode::prelude;

struct Entry {
    Keybind key;
    int id = 0;
};

static std::vector<Entry> s_entries;
static bool s_popupOpen = false;
static int s_autoPlayID = 0;   // level to start once it is open
static int s_searchID = 0;     // level currently being searched

static void loadEntries() {
    s_entries.clear();
    auto saved = Mod::get()->getSavedValue<matjson::Value>("hotkeys");
    for (auto const& item : saved) {
        Entry entry;
        if (auto key = Keybind::fromString(item["key"].asString().unwrapOr(""))) {
            entry.key = key.unwrap();
        }
        entry.id = static_cast<int>(item["id"].asInt().unwrapOr(0));
        s_entries.push_back(entry);
    }
}

static void saveEntries() {
    auto array = matjson::Value::array();
    for (auto const& entry : s_entries) {
        auto item = matjson::Value::object();
        item["key"] = entry.key.key == KEY_None ? std::string() : entry.key.toString();
        item["id"] = entry.id;
        array.push(std::move(item));
    }
    Mod::get()->setSavedValue("hotkeys", array);
}

static void notify(std::string const& text) {
    Notification::create(text, NotificationIcon::Info)->show();
}

static void openInfoLayer(GJGameLevel* level) {
    s_autoPlayID = level->m_levelID.value();
    auto scene = LevelInfoLayer::scene(level, false);
    CCDirector::sharedDirector()->pushScene(CCTransitionFade::create(.3f, scene));
}

// Fetches level info from the server if the level is not saved yet
class SearchDelegate : public LevelManagerDelegate {
    void finish(CCArray* levels) {
        auto glm = GameLevelManager::get();
        if (glm->m_levelManagerDelegate == this) glm->m_levelManagerDelegate = nullptr;

        int wanted = std::exchange(s_searchID, 0);
        if (!wanted || PlayLayer::get() || LevelEditorLayer::get()) return;

        if (levels) {
            for (auto level : CCArrayExt<GJGameLevel*>(levels)) {
                if (level->m_levelID.value() == wanted) return openInfoLayer(level);
            }
        }
        notify(fmt::format("Level {} not found", wanted));
    }
public:
    void loadLevelsFinished(CCArray* levels, char const*) override { finish(levels); }
    void loadLevelsFinished(CCArray* levels, char const*, int) override { finish(levels); }
    void loadLevelsFailed(char const*) override { finish(nullptr); }
    void loadLevelsFailed(char const*, int) override { finish(nullptr); }
};

static SearchDelegate s_delegate;

static void openLevel(int id) {
    if (PlayLayer::get() || LevelEditorLayer::get()) {
        return notify("Please leave the level first");
    }
    auto glm = GameLevelManager::get();

    // Official levels
    if (id >= 1 && id <= 22) {
        auto level = glm->getMainLevel(id, false);
        auto scene = PlayLayer::scene(level, false);
        CCDirector::sharedDirector()->pushScene(CCTransitionFade::create(.3f, scene));
        return;
    }

    if (auto saved = glm->getSavedLevel(id)) return openInfoLayer(saved);

    s_searchID = id;
    auto search = GJSearchObject::create(SearchType::Search, std::to_string(id));
    glm->m_levelManagerDelegate = &s_delegate;
    glm->getOnlineLevels(search);
    notify(fmt::format("Searching for level {}...", id));
}

// Presses play automatically once the level has loaded
class $modify(HotkeyInfoLayer, LevelInfoLayer) {
    struct Fields {
        float waited = 0.f;
    };

    void onEnterTransitionDidFinish() {
        LevelInfoLayer::onEnterTransitionDidFinish();
        if (s_autoPlayID && m_level && m_level->m_levelID.value() == s_autoPlayID) {
            s_autoPlayID = 0;
            this->schedule(schedule_selector(HotkeyInfoLayer::autoPlay), .1f);
        }
    }

    void autoPlay(float dt) {
        m_fields->waited += dt;
        if (m_level && !m_level->m_levelString.empty()) {
            this->unschedule(schedule_selector(HotkeyInfoLayer::autoPlay));
            this->onPlay(nullptr);
        }
        else if (m_fields->waited > 20.f) {
            this->unschedule(schedule_selector(HotkeyInfoLayer::autoPlay));
        }
    }
};

static bool isModifierKey(enumKeyCodes key) {
    switch (key) {
        case KEY_Shift: case KEY_Control: case KEY_Alt:
        case KEY_LeftShift: case KEY_RightShift:
        case KEY_LeftControl: case KEY_RightContol:
        case KEY_LeftMenu: case KEY_RightMenu:
        case KEY_LeftWindowsKey: case KEY_RightWindowsKey:
            return true;
        default:
            return false;
    }
}

class HotkeyPopup : public Popup {
protected:
    ScrollLayer* m_list = nullptr;
    int m_capturing = -1;

    bool init() {
        if (!Popup::init(360.f, 250.f)) return false;
        this->setTitle("Level Hotkeys");
        s_popupOpen = true;

        m_list = ScrollLayer::create({ 320.f, 150.f });
        m_mainLayer->addChildAtPosition(m_list, Anchor::Center, { 0.f, 0.f });

        auto menu = CCNode::create();
        menu->setContentSize({ 320.f, 35.f });
        menu->setAnchorPoint({ .5f, .5f });
        auto add = Button::createWithNode(ButtonSprite::create("+ New"), [this](auto) {
            s_entries.push_back({});
            saveEntries();
            m_capturing = -1;
            this->refresh();
        });
        menu->addChildAtPosition(add, Anchor::Center);
        m_mainLayer->addChildAtPosition(menu, Anchor::Bottom, { 0.f, 27.f });

        // Captures the next key while a hotkey is being recorded
        this->addEventListener(KeyboardInputEvent(), [this](KeyboardInputData& data) {
            if (m_capturing < 0 || data.action != KeyboardInputData::Action::Press) {
                return ListenerResult::Propagate;
            }
            if (isModifierKey(data.key)) return ListenerResult::Stop;
            if (data.key != KEY_Escape) {
                Keybind bind(data.key, data.modifiers);
                // Each combination can only be used once
                for (auto& other : s_entries) {
                    if (other.key == bind) other.key = Keybind();
                }
                s_entries[m_capturing].key = bind;
                saveEntries();
            }
            m_capturing = -1;
            // Rebuild the list on the next frame
            queueInMainThread([self = Ref(this)] { self->refresh(); });
            return ListenerResult::Stop;
        }, -1000);

        this->refresh();
        return true;
    }

    void refresh() {
        auto content = m_list->m_contentLayer;
        content->removeAllChildren();
        float height = std::max(150.f, s_entries.size() * 35.f);
        content->setContentSize({ 320.f, height });

        for (int i = 0; i < static_cast<int>(s_entries.size()); i++) {
            auto const& entry = s_entries[i];
            float y = height - 17.5f - i * 35.f;

            std::string text = m_capturing == i ? "Press a key..."
                : entry.key.key == KEY_None ? "Set Hotkey"
                : entry.key.toString();
            auto label = ButtonSprite::create(text.c_str(), 130, true, "bigFont.fnt", "GJ_button_04.png", 28.f, .6f);
            auto keyButton = Button::createWithNode(label, [this, i](auto) {
                m_capturing = i;
                queueInMainThread([self = Ref(this)] { self->refresh(); });
            });
            keyButton->setPosition({ 75.f, y });
            content->addChild(keyButton);

            auto input = TextInput::create(120.f, "Level ID");
            input->setCommonFilter(CommonFilter::Uint);
            input->setMaxCharCount(10);
            if (entry.id > 0) input->setString(std::to_string(entry.id));
            input->setCallback([i](std::string const& value) {
                if (i < static_cast<int>(s_entries.size())) {
                    s_entries[i].id = geode::utils::numFromString<int>(value).unwrapOr(0);
                    saveEntries();
                }
            });
            input->setPosition({ 215.f, y });
            content->addChild(input);

            auto remove = Button::createWithSpriteFrameName("GJ_deleteBtn_001.png", [this, i](auto) {
                queueInMainThread([self = Ref(this), i] {
                    if (i >= static_cast<int>(s_entries.size())) return;
                    s_entries.erase(s_entries.begin() + i);
                    saveEntries();
                    self->m_capturing = -1;
                    self->refresh();
                });
            });
            remove->setScale(.6f);
            remove->setPosition({ 298.f, y });
            content->addChild(remove);
        }
        m_list->scrollToTop();
    }

    void onClose(CCObject* sender) override {
        s_popupOpen = false;
        Popup::onClose(sender);
    }

public:
    static HotkeyPopup* create() {
        auto ret = new HotkeyPopup();
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

$on_mod(Loaded) {
    loadEntries();

    ButtonSettingPressedEventV3(Mod::get(), "manage").listen([](std::string_view) {
        HotkeyPopup::create()->show();
    }).leak();

    KeyboardInputEvent().listen([](KeyboardInputData& data) {
        if (s_popupOpen || data.action != KeyboardInputData::Action::Press) {
            return ListenerResult::Propagate;
        }
        // While typing in a text field, only allow Ctrl or Alt combinations
        if (CCIMEDispatcher::sharedDispatcher()->hasDelegate() &&
            !(data.modifiers.value & (KeyboardModifier::Control | KeyboardModifier::Alt))) {
            return ListenerResult::Propagate;
        }
        Keybind pressed(data.key, data.modifiers);
        for (auto const& entry : s_entries) {
            if (entry.id > 0 && entry.key.key != KEY_None && entry.key == pressed) {
                queueInMainThread([id = entry.id] { openLevel(id); });
                return ListenerResult::Stop;
            }
        }
        return ListenerResult::Propagate;
    }).leak();
}
