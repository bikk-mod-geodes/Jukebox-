#include <Geode/Geode.hpp>
#include <Geode/modify/LevelInfoLayer.hpp>
#include <Geode/modify/CustomSongWidget.hpp>
#include <Geode/modify/MusicDownloadManager.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/modify/PlayLayer.hpp>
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


static std::string str(matjson::Value const& v, char const* key, std::string const& other = "") {
    return v[key].asString().unwrapOr(other);
}
static std::string newName(char const* ext) {
    std::error_code e;
    fs::create_directories(songDir(), e);
    return fmt::format("{}{}", std::chrono::system_clock::now().time_since_epoch().count(), ext);
}
static void say(char const* text) {
    Notification::create(text)->show();
}
static void saveSong(std::string name, std::string artist, std::string level, int offset, std::string file) {
    auto songs = loadSongs();
    songs.push(matjson::makeObject({ { "name", name }, { "artist", artist }, { "level", level }, { "offset", offset }, { "file", file } }));
    Mod::get()->setSavedValue("songs", songs);
}

static void panel(CCNode* parent, CCPoint pos, CCSize size, ccColor3B color) {
    auto bg = CCScale9Sprite::create("square02b_001.png");
    bg->setContentSize(size * 2.f);
    bg->setScale(.5f);
    bg->setColor(color);
    bg->setPosition(pos);
    parent->addChild(bg);
}
static void text(CCNode* parent, std::string const& value, CCPoint pos, float scale, float width, ccColor3B color = { 245, 246, 251 }) {
    auto label = CCLabelBMFont::create(value.c_str(), "bigFont.fnt");
    label->setAnchorPoint({ 0.f, .5f });
    label->limitLabelWidth(width, scale, .1f);
    label->setColor(color);
    label->setPosition(pos);
    parent->addChild(label);
}
static constexpr ccColor3B PANEL = { 23, 25, 35 }, PURPLE = { 139, 92, 246 }, DARK = { 34, 37, 54 }, MUTED = { 146, 153, 173 };

template <class F>
static void button(CCMenu* menu, char const* label, CCPoint pos, float width, ccColor3B color, F callback) {
    auto node = CCNode::create();
    node->setContentSize({ width, 20.f });
    node->setAnchorPoint({ .5f, .5f });
    panel(node, { width / 2.f, 10.f }, { width, 20.f }, color);
    auto t = CCLabelBMFont::create(label, "bigFont.fnt");
    t->limitLabelWidth(width - 8.f, .35f, .1f);
    t->setPosition({ width / 2.f, 10.f });
    node->addChild(t);
    auto item = CCMenuItemExt::createSpriteExtra(node, [callback](auto) { callback(); });
    item->setPosition(pos);
    menu->addChild(item);
}
static CCMenu* newMenu(CCNode* parent) {
    auto menu = CCMenu::create();
    menu->setPosition({ 0.f, 0.f });
    parent->addChild(menu, 1);
    return menu;
}
static TextInput* input(CCNode* parent, char const* hint, CCPoint pos, float width) {
    auto box = TextInput::create(width, hint);
    box->setCommonFilter(CommonFilter::Any);
    box->setScale(.8f);
    box->setPosition(pos);
    parent->addChild(box);
    return box;
}

class ImportPopup : public Popup {
    bool m_hosted = false;
    fs::path m_file;
    TextInput *m_name, *m_artist, *m_level, *m_offset, *m_url;
    CCNode* m_source = nullptr;
    geode::Function<void()> m_done;
    async::TaskHolder<file::PickResult> m_picker;
    async::TaskHolder<web::WebResponse> m_web;

    bool init(geode::Function<void()> done) {
        if (!Popup::init(300.f, 270.f)) return false;
        m_done = std::move(done);
        this->setTitle("Import song");
        button(m_buttonMenu, "Local", { 100.f, 228.f }, 90.f, DARK, [this] { this->source(false); });
        button(m_buttonMenu, "Hosted", { 200.f, 228.f }, 90.f, DARK, [this] { this->source(true); });
        m_name = input(m_mainLayer, "Song name *", { 150.f, 196.f }, 300.f);
        m_artist = input(m_mainLayer, "Artist name *", { 150.f, 166.f }, 300.f);
        m_level = input(m_mainLayer, "Level name (optional)", { 150.f, 136.f }, 300.f);
        m_offset = input(m_mainLayer, "Start offset (ms)", { 150.f, 106.f }, 300.f);
        m_url = input(m_mainLayer, "https://example.com/song.mp3", { 150.f, 72.f }, 300.f);
        m_source = CCNode::create();
        m_mainLayer->addChild(m_source);
        button(m_buttonMenu, "Cancel", { 100.f, 30.f }, 90.f, DARK, [this] { this->onClose(nullptr); });
        button(m_buttonMenu, "Add song", { 200.f, 30.f }, 90.f, PURPLE, [this] { this->add(); });
        this->source(false);
        return true;
    }
    void source(bool hosted) {
        m_hosted = hosted;
        m_url->setVisible(hosted);
        m_url->setEnabled(hosted);
        queueInMainThread([self = Ref(this)] { self->drawPicker(); });
    }
    void drawPicker() {
        m_source->removeAllChildren();
        if (m_hosted) return;
        auto label = m_file.empty() ? std::string("Browse audio file") : utils::string::pathToString(m_file.filename());
        button(newMenu(m_source), label.c_str(), { 150.f, 72.f }, 240.f, DARK, [this] { this->browse(); });
    }
    void browse() {
        file::FilePickOptions options;
        options.filters.push_back({ "Audio", { "*.mp3", "*.ogg", "*.wav", "*.flac" } });
        m_picker.spawn(file::pick(file::PickMode::OpenFile, options), [this](file::PickResult result) {
            if (result.isErr()) return;
            auto picked = result.unwrap();
            if (!picked) return;
            m_file = *picked;
            if (m_name->getString().empty()) m_name->setString(utils::string::pathToString(m_file.stem()));
            this->drawPicker();
        });
    }
    void add() {
        std::string name = m_name->getString(), artist = m_artist->getString(), level = m_level->getString();
        int offset = utils::numFromString<int>(m_offset->getString()).unwrapOr(0);
        if (name.empty() || artist.empty()) return say("Enter a song and artist name");
        if (!m_hosted) {
            if (m_file.empty()) return say("Select an audio file first");
            auto file = newName("") + utils::string::pathToString(m_file.extension());
            std::error_code e;
            fs::copy_file(m_file, songDir() / file, e);
            if (e) return say("Couldn't copy that file");
            saveSong(name, artist, level, offset, file);
            return this->finish();
        }
        std::string url = m_url->getString();
        if (!url.starts_with("https://")) return say("Enter an https link");
        say("Downloading...");
        m_web.spawn(web::WebRequest().get(url), [this, name, artist, level, offset](web::WebResponse res) {
            auto file = newName(".mp3");
            if (!res.ok() || res.into(songDir() / file).isErr()) return say("Download failed");
            saveSong(name, artist, level, offset, file);
            this->finish();
        });
    }
    void finish() {
        m_done();
        this->onClose(nullptr);
    }
public:
    static ImportPopup* create(geode::Function<void()> done) {
        auto p = new ImportPopup();
        if (p->init(std::move(done))) { p->autorelease(); return p; }
        delete p;
        return nullptr;
    }
};

static matjson::Value loadIndexes() {
    auto saved = Mod::get()->getSavedValue<matjson::Value>("indexes");
    if (saved.isArray()) return saved;
    auto list = matjson::Value::array();
    for (std::string name : { "auto-nong-index", "sfh-index" }) {
        auto url = "https://raw.githubusercontent.com/FlafyDev/auto-nong-indexes/v2/" + name + ".min.json";
        list.push(matjson::makeObject({ { "label", name }, { "url", url }, { "file", name + ".json" }, { "on", false } }));
    }
    return list;
}
static fs::path indexPath(std::string const& file) {
    std::error_code e;
    fs::create_directories(Mod::get()->getSaveDir() / "indexes", e);
    return Mod::get()->getSaveDir() / "indexes" / file;
}

class JukeboxPopup : public Popup {
    struct Entry { std::string name, artist, url; };
    int m_songID = 0, m_tab = 0;
    std::vector<Entry> m_entries;
    CCNode* m_page = nullptr;
    TextInput *m_search, *m_link;
    async::TaskHolder<file::PickResult> m_picker;
    async::TaskHolder<web::WebResponse> m_web;

    bool init(int songID) {
        if (!Popup::init(420.f, 290.f)) return false;
        m_songID = songID;
        panel(m_mainLayer, { 210.f, 145.f }, { 414.f, 284.f }, { 11, 12, 18 });
        auto logo = CCSprite::create("button.png"_spr);
        logo->setPosition({ 52.f, 264.f });
        logo->setScale(.8f);
        m_mainLayer->addChild(logo);
        text(m_mainLayer, "JUKEBOX+", { 70.f, 269.f }, .5f, 110.f);
        text(m_mainLayer, "NONG MUSIC MANAGER", { 70.f, 256.f }, .25f, 110.f, MUTED);
        auto menu = newMenu(m_mainLayer);
        button(menu, "Discord", { 225.f, 264.f }, 60.f, DARK, [] { web::openLinkInBrowser("https://discord.gg/fM8ka7Dwu"); });
        button(menu, "Settings", { 295.f, 264.f }, 65.f, DARK, [this] { this->open(3); });
        button(menu, "+ Import", { 370.f, 264.f }, 70.f, PURPLE, [this] { this->import(); });

        panel(m_mainLayer, { 210.f, 227.f }, { 396.f, 42.f }, { 36, 27, 57 });
        text(m_mainLayer, "GEOMETRY DASH MUSIC HUB", { 22.f, 239.f }, .22f, 200.f, { 196, 181, 253 });
        text(m_mainLayer, "Your soundtrack, organized.", { 22.f, 223.f }, .5f, 360.f);

        char const* tabs[] = { "Full NONG Library", "Stored NONGs", "Current level", "Settings" };
        for (int i = 0; i < 4; i++) {
            button(menu, tabs[i], { 62.f + i * 99.f, 193.f }, 95.f, DARK, [this, i] { this->open(i); });
        }
        m_page = CCNode::create();
        m_mainLayer->addChild(m_page, 2);
        m_search = input(m_mainLayer, "Search songs or artists...", { 300.f, 168.f }, 200.f);
        m_search->setCallback([this](auto const&) { this->later(); });
        m_link = input(m_mainLayer, "https://.../index.json", { 100.f, 168.f }, 180.f);
        this->loadEntries();
        this->open(0);
        return true;
    }
    void later() {
        queueInMainThread([self = Ref(this)] { self->draw(); });
    }
    void open(int tab) {
        m_tab = tab;
        m_search->setVisible(tab == 0);
        m_search->setEnabled(tab == 0);
        m_link->setVisible(tab == 3);
        m_link->setEnabled(tab == 3);
        this->later();
    }
    void import() {
        ImportPopup::create([self = Ref(this)] { self->open(1); })->show();
    }
    void loadEntries() {
        m_entries.clear();
        for (auto& index : loadIndexes()) {
            if (!index["on"].asBool().unwrapOr(false)) continue;
            auto data = file::readJson(indexPath(str(index, "file")));
            if (data.isErr()) continue;
            auto json = data.unwrap();
            for (auto& group : json["nongs"]) {
                for (auto& song : group) {
                    auto url = str(song, "url");
                    if (!url.empty()) m_entries.push_back({ str(song, "name"), str(song, "artist"), url });
                }
            }
        }
    }
    void store(Entry entry) {
        say("Downloading...");
        m_web.spawn(web::WebRequest().get(entry.url), [this, entry](web::WebResponse res) {
            auto file = newName(".mp3");
            if (!res.ok() || res.into(songDir() / file).isErr()) return say("Download failed");
            saveSong(entry.name, entry.artist, "", 0, file);
            say("Added to Stored NONGs");
        });
    }
    void use(std::string const& file) {
        Mod::get()->setSavedValue(activeKey(m_songID), file);
        if (auto layer = CCDirector::get()->getRunningScene()->getChildByType<LevelInfoLayer>(0)) {
            if (layer->m_songWidget) layer->m_songWidget->updateSongInfo();
        }
        this->later();
    }
    void removeSong(std::string const& file) {
        auto kept = matjson::Value::array();
        for (auto& song : loadSongs()) if (str(song, "file") != file) kept.push(song);
        Mod::get()->setSavedValue("songs", kept);
        std::error_code e;
        fs::remove(songDir() / file, e);
        this->later();
    }
    void toggle(int at) {
        auto list = loadIndexes();
        int i = 0;
        for (auto& index : list) {
            if (i++ != at) continue;
            bool on = !index["on"].asBool().unwrapOr(false);
            index["on"] = on;
            Mod::get()->setSavedValue("indexes", list);
            std::error_code e;
            auto path = indexPath(str(index, "file"));
            if (on && !fs::exists(path, e)) return this->fetch(str(index, "url"), path);
            break;
        }
        this->loadEntries();
        this->later();
    }
    void fetch(std::string const& url, fs::path path) {
        say("Loading index...");
        m_web.spawn(web::WebRequest().get(url), [this, path](web::WebResponse res) {
            if (!res.ok() || res.into(path).isErr()) return say("Couldn't load that index");
            this->loadEntries();
            this->later();
            say("Index loaded");
        });
    }
    void addIndex(std::string label, std::string url, std::string file) {
        auto list = loadIndexes();
        list.push(matjson::makeObject({ { "label", label }, { "url", url }, { "file", file }, { "on", true } }));
        Mod::get()->setSavedValue("indexes", list);
    }
    void addUrl() {
        std::string url = m_link->getString();
        if (!url.starts_with("https://")) return say("Enter an https link");
        auto file = newName(".json");
        this->addIndex(url, url, file);
        m_link->setString("");
        this->fetch(url, indexPath(file));
        this->later();
    }
    void chooseJson() {
        file::FilePickOptions options;
        options.filters.push_back({ "JSON", { "*.json" } });
        m_picker.spawn(file::pick(file::PickMode::OpenFile, options), [this](file::PickResult result) {
            if (result.isErr()) return;
            auto picked = result.unwrap();
            if (!picked) return;
            auto data = file::readJson(*picked);
            if (data.isErr() || !data.unwrap().contains("nongs")) return say("That file isn't a NONG index");
            auto file = newName(".json");
            std::error_code e;
            fs::copy_file(*picked, indexPath(file), e);
            this->addIndex(utils::string::pathToString(picked->filename()), "", file);
            this->loadEntries();
            this->later();
        });
    }

    void draw() {
        m_page->removeAllChildren();
        float top = m_tab == 0 || m_tab == 3 ? 150.f : 178.f;
        auto list = ScrollLayer::create({ 396.f, top - 12.f });
        list->setPosition({ 12.f, 12.f });
        m_page->addChild(list);
        auto content = list->m_contentLayer;
        std::vector<geode::Function<void(CCNode*, CCMenu*)>> rows;
        auto songs = loadSongs();
        auto active = Mod::get()->getSavedValue<std::string>(activeKey(m_songID));

        if (m_tab == 0) {
            auto query = utils::string::toLower(std::string(m_search->getString()));
            for (auto& entry : m_entries) {
                if (rows.size() >= 30) break;
                if (utils::string::toLower(entry.name + " " + entry.artist).find(query) == std::string::npos) continue;
                rows.push_back([this, entry](CCNode* row, CCMenu* menu) {
                    text(row, entry.name, { 12.f, 22.f }, .4f, 290.f);
                    text(row, entry.artist, { 12.f, 9.f }, .28f, 290.f, MUTED);
                    button(menu, "+ Store", { 355.f, 16.f }, 60.f, PURPLE, [this, entry] { this->store(entry); });
                });
            }
            text(m_page, fmt::format("{} songs", m_entries.size()), { 16.f, 168.f }, .35f, 180.f, MUTED);
        }
        if (m_tab == 1) {
            for (auto& song : songs) {
                auto file = str(song, "file"), name = str(song, "name"), level = str(song, "level");
                auto sub = str(song, "artist", "Unknown") + (level.empty() ? "" : " - " + level);
                rows.push_back([this, file, name, sub](CCNode* row, CCMenu* menu) {
                    text(row, name, { 12.f, 22.f }, .4f, 260.f);
                    text(row, sub, { 12.f, 9.f }, .28f, 260.f, MUTED);
                    button(menu, "Use", { 310.f, 16.f }, 45.f, PURPLE, [this, file] { this->use(file); });
                    button(menu, "Remove", { 362.f, 16.f }, 52.f, DARK, [this, file] { this->removeSong(file); });
                });
            }
        }
        if (m_tab == 2) {
            std::string name = "Original level song", artist = "Geometry Dash";
            for (auto& song : songs) {
                if (str(song, "file") == active) { name = str(song, "name"); artist = str(song, "artist", "Unknown"); }
            }
            rows.push_back([this, name, artist](CCNode* row, CCMenu* menu) {
                text(row, name, { 12.f, 22.f }, .45f, 270.f);
                text(row, artist, { 12.f, 9.f }, .3f, 270.f, MUTED);
                button(menu, "Original", { 355.f, 16.f }, 60.f, DARK, [this] { this->use(""); });
            });
        }
        if (m_tab == 3) {
            auto top2 = newMenu(m_page);
            button(top2, "+ Add URL", { 230.f, 168.f }, 80.f, DARK, [this] { this->addUrl(); });
            button(top2, "Choose JSON file", { 345.f, 168.f }, 120.f, PURPLE, [this] { this->chooseJson(); });
            int i = 0;
            for (auto& index : loadIndexes()) {
                auto label = str(index, "label");
                bool on = index["on"].asBool().unwrapOr(false);
                int at = i++;
                rows.push_back([this, label, on, at](CCNode* row, CCMenu* menu) {
                    text(row, label, { 12.f, 16.f }, .35f, 320.f);
                    auto box = CCMenuItemExt::createTogglerWithStandardSprites(.6f, [this, at](auto) { this->toggle(at); });
                    box->toggle(on);
                    box->setPosition({ 370.f, 16.f });
                    menu->addChild(box);
                });
            }
        }

        float height = std::max(top - 12.f, rows.size() * 36.f);
        content->setContentSize({ 396.f, height });
        float y = height - 34.f;
        for (auto& build : rows) {
            auto row = CCNode::create();
            row->setPosition({ 0.f, y });
            content->addChild(row);
            panel(row, { 198.f, 16.f }, { 394.f, 32.f }, PANEL);
            build(row, newMenu(row));
            y -= 36.f;
        }
        if (rows.empty()) {
            text(content, m_tab == 0 ? "Turn on an index in Settings, or import a song." : "No stored NONGs yet.",
                { 20.f, height / 2.f }, .35f, 356.f, MUTED);
        }
        list->moveToTop();
    }
public:
    static JukeboxPopup* create(int songID) {
        auto p = new JukeboxPopup();
        if (p->init(songID)) { p->autorelease(); return p; }
        delete p;
        return nullptr;
    }
};

class $modify(PlayLayer) {
    void startMusic() {
        float extra = 0.f;
        if (m_level && m_levelSettings) {
            auto active = Mod::get()->getSavedValue<std::string>(activeKey(m_level->m_songID));
            for (auto& song : loadSongs()) {
                if (!active.empty() && str(song, "file") == active) extra = song["offset"].asInt().unwrapOr(0) / 1000.f;
            }
        }
        if (extra != 0.f) m_levelSettings->m_songOffset += extra;
        PlayLayer::startMusic();
        if (extra != 0.f) m_levelSettings->m_songOffset -= extra;
    }
};

class $modify(JukeboxLevelInfo, LevelInfoLayer) {
    bool init(GJGameLevel* level, bool challenge) {
        if (!LevelInfoLayer::init(level, challenge)) return false;
        auto sprite = CCSprite::create("button.png"_spr);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [this](auto) {
            int songID = m_level->m_songID;
            if (songID <= 0) {
                FLAlertLayer::create("Jukebox+", "This level doesn't use a custom song.", "OK")->show();
                return;
            }
            JukeboxPopup::create(songID)->show();
        });
        // top-right corner of the song box, in screen coordinates
        auto winSize = CCDirector::get()->getWinSize();
        auto menu = CCMenu::create();
        menu->setPosition({ 0.f, 0.f });
        menu->setID("jukebox-plus-menu"_spr);
        button->setPosition({ winSize.width / 2.f + 149.f, 89.f });
        menu->addChild(button);
        this->addChild(menu, 20);
        // run again now that the song box labels have their IDs
        if (m_songWidget) m_songWidget->updateSongInfo();
        return true;
    }
};

class $modify(CustomSongWidget) {
    void setText(char const* id, std::string const& text) {
        auto label = typeinfo_cast<CCLabelBMFont*>(this->getChildByIDRecursive(id));
        if (!label) return;
        float scale = label->getScale();
        label->setString(text.c_str());
        label->limitLabelWidth(230.f, scale, .1f);
    }

    void updateSongInfo() {
        CustomSongWidget::updateSongInfo();
        if (!m_songInfoObject) return;
        auto active = Mod::get()->getSavedValue<std::string>(activeKey(m_songInfoObject->m_songID));
        if (active.empty()) return;
        for (auto& song : loadSongs()) {
            if (song["file"].asString().unwrapOr("") != active) continue;
            std::error_code error;
            auto bytes = fs::file_size(songDir() / active, error);
            if (error) return;
            this->setText("song-name-label", song["name"].asString().unwrapOr("Unknown"));
            this->setText("artist-label", "By: " + song["artist"].asString().unwrapOr("Unknown"));
            this->setText("id-and-size-label", fmt::format("SongID: NONG  Size: {:.2f}MB", bytes / 1048576.0));
            return;
        }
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
