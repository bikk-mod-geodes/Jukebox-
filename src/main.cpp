#include <Geode/Geode.hpp>
#include <Geode/modify/LevelInfoLayer.hpp>
#include <Geode/modify/MusicDownloadManager.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/file.hpp>
#include <chrono>

using namespace geode::prelude;
namespace fs = std::filesystem;

static std::string activeKey(int songID) {
    return fmt::format("active-{}", songID);
}

static fs::path songDir() {
    return Mod::get()->getSaveDir() / "songs";
}

static matjson::Value loadSongs() {
    auto songs = Mod::get()->getSavedValue<matjson::Value>("songs");
    return songs.isArray() ? songs : matjson::Value::array();
}

class JukeboxPopup : public Popup {
protected:
    int m_songID = 0;
    ScrollLayer* m_list = nullptr;
    async::TaskHolder<file::PickResult> m_picker;

    bool init(int songID) {
        if (!Popup::init(360.f, 250.f)) return false;
        m_songID = songID;
        this->setTitle("Jukebox+");

        m_list = ScrollLayer::create({ 320.f, 150.f });
        m_list->setPosition({ 20.f, 55.f });
        m_mainLayer->addChild(m_list);

        this->addButton("Import", { 75.f, 30.f }, [this] { this->import(); });
        this->addButton("Original", { 180.f, 30.f }, [this] {
            Mod::get()->setSavedValue<std::string>(activeKey(m_songID), "");
            this->refresh();
        });
        this->addButton("Discord", { 285.f, 30.f }, [] {
            web::openLinkInBrowser("https://discord.gg/fM8ka7Dwu");
        });

        this->refresh();
        return true;
    }

    template <class F>
    void addButton(char const* text, CCPoint pos, F callback, CCNode* menu = nullptr, float scale = .7f) {
        auto sprite = ButtonSprite::create(text);
        sprite->setScale(scale);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [callback](auto) { callback(); });
        button->setPosition(pos);
        (menu ? menu : m_buttonMenu)->addChild(button);
    }

    void import() {
        file::FilePickOptions options;
        options.filters.push_back({ "Audio", { "*.mp3", "*.ogg", "*.wav", "*.flac" } });
        m_picker.spawn(
            file::pick(file::PickMode::OpenFile, options),
            [this](file::PickResult result) {
                if (result.isErr()) return;
                auto picked = result.unwrap();
                if (!picked) return;
                fs::path source = *picked;

                std::error_code error;
                fs::create_directories(songDir(), error);
                auto stamp = std::chrono::system_clock::now().time_since_epoch().count();
                auto fileName = fmt::format("{}{}", stamp, utils::string::pathToString(source.extension()));
                fs::copy_file(source, songDir() / fileName, error);
                if (error) {
                    Notification::create("Couldn't copy that file", NotificationIcon::Error)->show();
                    return;
                }

                auto songs = loadSongs();
                songs.push(matjson::makeObject({
                    { "name", utils::string::pathToString(source.stem()) },
                    { "file", fileName }
                }));
                Mod::get()->setSavedValue("songs", songs);
                this->refresh();
            }
        );
    }

    void remove(std::string const& fileName) {
        auto kept = matjson::Value::array();
        for (auto& song : loadSongs()) {
            if (song["file"].asString().unwrapOr("") != fileName) kept.push(song);
        }
        Mod::get()->setSavedValue("songs", kept);
        std::error_code error;
        fs::remove(songDir() / fileName, error);
        this->refresh();
    }

    void refresh() {
        auto content = m_list->m_contentLayer;
        content->removeAllChildren();

        auto songs = loadSongs();
        auto active = Mod::get()->getSavedValue<std::string>(activeKey(m_songID));
        float height = std::max(150.f, songs.size() * 32.f);
        content->setContentSize({ 320.f, height });

        float y = height - 16.f;
        for (auto& song : songs) {
            auto name = song["name"].asString().unwrapOr("Unknown");
            auto fileName = song["file"].asString().unwrapOr("");

            auto label = CCLabelBMFont::create(name.c_str(), "bigFont.fnt");
            label->setAnchorPoint({ 0.f, .5f });
            label->limitLabelWidth(180.f, .5f, .1f);
            label->setPosition({ 8.f, y });
            if (fileName == active) label->setColor({ 120, 255, 120 });
            content->addChild(label);

            auto menu = CCMenu::create();
            menu->setPosition({ 0.f, 0.f });
            content->addChild(menu);
            this->addButton("Use", { 230.f, y }, [this, fileName] {
                Mod::get()->setSavedValue(activeKey(m_songID), fileName);
                this->refresh();
            }, menu, .55f);
            this->addButton("X", { 290.f, y }, [this, fileName] {
                this->remove(fileName);
            }, menu, .55f);
            y -= 32.f;
        }
        m_list->moveToTop();
    }

public:
    static JukeboxPopup* create(int songID) {
        auto popup = new JukeboxPopup();
        if (popup->init(songID)) {
            popup->autorelease();
            return popup;
        }
        delete popup;
        return nullptr;
    }
};

class $modify(JukeboxLevelInfo, LevelInfoLayer) {
    bool init(GJGameLevel* level, bool challenge) {
        if (!LevelInfoLayer::init(level, challenge)) return false;
        if (!m_songWidget || !m_songWidget->m_bgSpr) return true;

        auto sprite = CircleButtonSprite::create(CCLabelBMFont::create("J+", "bigFont.fnt"));
        sprite->setScale(.6f);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [this](auto) {
            int songID = m_level->m_songID;
            if (songID <= 0) {
                FLAlertLayer::create("Jukebox+", "This level doesn't use a custom song.", "OK")->show();
                return;
            }
            JukeboxPopup::create(songID)->show();
        });
        auto bg = m_songWidget->m_bgSpr;
        auto size = bg->getScaledContentSize();
        auto menu = CCMenu::create();
        menu->setPosition({ 0.f, 0.f });
        menu->setID("jukebox-plus-menu"_spr);
        button->setPosition(bg->getPosition() + CCPoint { size.width / 2.f, size.height / 2.f });
        menu->addChild(button);
        m_songWidget->addChild(menu, 10);
        return true;
    }
};

class $modify(MusicDownloadManager) {
    gd::string pathForSong(int songID) {
        auto fileName = Mod::get()->getSavedValue<std::string>(activeKey(songID));
        if (!fileName.empty()) {
            auto path = songDir() / fileName;
            std::error_code error;
            if (fs::exists(path, error)) return utils::string::pathToString(path);
        }
        return MusicDownloadManager::pathForSong(songID);
    }
};
