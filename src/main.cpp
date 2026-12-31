#include <Geode/Geode.hpp>
#include <Geode/modify/LevelInfoLayer.hpp>
#include <Geode/modify/CustomSongWidget.hpp>
#include <Geode/modify/MusicDownloadManager.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/web.hpp>
#include <imgui-cocos.hpp>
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


namespace jbmenu {
    struct Entry { std::string name, artist, url; int offset; };
    static std::vector<Entry> entries;
    static int songID = 0, wantTab = -1;
    static bool importing = false, hosted = false;
    static char storedSearch[128], search[128], link[512], name[128], artist[128], level[128], url[512];
    static int offset = 0;
    static fs::path picked;
    // never destroyed, so nothing runs during game shutdown
    static auto& picker = *new async::TaskHolder<file::PickResult>;
    static auto& net = *new async::TaskHolder<web::WebResponse>;

    static void loadEntries() {
        entries.clear();
        for (auto& index : loadIndexes()) {
            if (!index["on"].asBool().unwrapOr(false)) continue;
            auto data = file::readJson(indexPath(str(index, "file")));
            if (data.isErr()) continue;
            auto json = data.unwrap();
            auto add = [](matjson::Value const& song) {
                auto link = str(song, "url");
                if (!link.empty()) entries.push_back({ str(song, "name"), str(song, "artist"), link,
                    static_cast<int>(song["startOffset"].asInt().unwrapOr(0)) });
            };
            // a plain list (Song Hub) or the Jukebox "nongs" layout
            if (json.isArray()) for (auto& song : json) add(song);
            else for (auto& group : json["nongs"]) for (auto& song : group) add(song);
        }
    }
    static FMOD::Sound* sound = nullptr;
    static FMOD::Channel* channel = nullptr;
    static std::string playing, editing;
    static char editName[128], editArtist[128], editLevel[128];
    static int editOffset = 0;
    static bool confirmAll = false;

    static void stopPreview() {
        if (playing.empty()) return;
        if (channel) channel->stop();
        if (sound) sound->release();
        channel = nullptr;
        sound = nullptr;
        playing.clear();
        FMODAudioEngine::get()->m_backgroundMusicChannel->setPaused(false);
    }
    static void preview(std::string const& file, int ms) {
        stopPreview();
        auto engine = FMODAudioEngine::get();
        auto path = utils::string::pathToString(songDir() / file);
        if (engine->m_system->createSound(path.c_str(), FMOD_CREATESTREAM | FMOD_LOOP_OFF, nullptr, &sound) != FMOD_OK
            || engine->m_system->playSound(sound, nullptr, true, &channel) != FMOD_OK) {
            if (sound) sound->release();
            sound = nullptr;
            return say("Couldn't play that song");
        }
        engine->m_backgroundMusicChannel->setPaused(true);
        channel->setPosition(std::max(ms, 0), FMOD_TIMEUNIT_MS);
        channel->setPaused(false);
        playing = file;
    }

    static void use(std::string file) {
        Mod::get()->setSavedValue(activeKey(songID), file);
        queueInMainThread([] {
            if (auto layer = CCDirector::get()->getRunningScene()->getChildByType<LevelInfoLayer>(0)) {
                if (layer->m_songWidget) layer->m_songWidget->updateSongInfo();
            }
        });
    }
    static void removeSong(std::string const& file) {
        auto kept = matjson::Value::array();
        for (auto& song : loadSongs()) if (str(song, "file") != file) kept.push(song);
        Mod::get()->setSavedValue("songs", kept);
        std::error_code e;
        fs::remove(songDir() / file, e);
        if (Mod::get()->getSavedValue<std::string>(activeKey(songID)) == file) use("");
        if (playing == file) stopPreview();
    }
    static void download(std::string link, std::string n, std::string a, std::string l, int o) {
        say("Downloading...");
        net.spawn(web::WebRequest().get(link), [n, a, l, o](web::WebResponse res) {
            auto file = newName(".mp3");
            if (!res.ok() || res.into(songDir() / file).isErr()) return say("Download failed");
            saveSong(n, a, l, o, file);
            say("Added to Stored NONGs");
        });
    }
    static void fetch(std::string const& from, fs::path to) {
        say("Loading index...");
        net.spawn(web::WebRequest().get(from), [to](web::WebResponse res) {
            if (!res.ok() || res.into(to).isErr()) return say("Couldn't load that index");
            loadEntries();
            say("Index loaded");
        });
    }
    static void addIndex(std::string label, std::string from, std::string file) {
        auto list = loadIndexes();
        list.push(matjson::makeObject({ { "label", label }, { "url", from }, { "file", file }, { "on", true } }));
        Mod::get()->setSavedValue("indexes", list);
    }
    static void openPicker(bool json) {
        file::FilePickOptions options;
        if (json) options.filters.push_back({ "JSON", { "*.json" } });
        else options.filters.push_back({ "Audio", { "*.mp3", "*.ogg", "*.wav", "*.flac" } });
        picker.spawn(file::pick(file::PickMode::OpenFile, options), [json](file::PickResult result) {
            if (result.isErr()) return;
            auto chosen = result.unwrap();
            if (!chosen) return;
            if (!json) { picked = *chosen; return; }
            auto data = file::readJson(*chosen);
            if (data.isErr() || (!data.unwrap().isArray() && !data.unwrap().contains("nongs"))) return say("That file isn't a NONG index");
            auto file = newName(".json");
            std::error_code e;
            fs::copy_file(*chosen, indexPath(file), e);
            addIndex(utils::string::pathToString(chosen->filename()), "", file);
            loadEntries();
        });
    }

    // open the file window after ImGui has finished drawing, not in the middle of it
    static void browse(bool json) {
        queueInMainThread([json] { openPicker(json); });
    }

    // faint purple halo around the last widget (width 0 means its full size)
    static void glow(float width = 0.f) {
        auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        if (width > 0.f) b.x = a.x + width;
        for (int i = 1; i <= 4; i++) {
            ImGui::GetWindowDrawList()->AddRect(ImVec2(a.x - i, a.y - i), ImVec2(b.x + i, b.y + i),
                IM_COL32(139, 92, 246, (5 - i) * 11), 10.f + i, 0, 1.5f);
        }
    }
    static bool lit(bool result, float width = 0.f) {
        glow(width);
        return result;
    }

    static void drawImport() {
        if (lit(ImGui::RadioButton("Local", !hosted), ImGui::GetFrameHeight())) hosted = false;
        ImGui::SameLine();
        if (lit(ImGui::RadioButton("Hosted", hosted), ImGui::GetFrameHeight())) hosted = true;
        lit(ImGui::InputText("Song name *", name, sizeof(name)), ImGui::CalcItemWidth());
        lit(ImGui::InputText("Artist name *", artist, sizeof(artist)), ImGui::CalcItemWidth());
        lit(ImGui::InputText("Level name (optional)", level, sizeof(level)), ImGui::CalcItemWidth());
        lit(ImGui::InputInt("Start offset (ms)", &offset), ImGui::CalcItemWidth());
        if (hosted) lit(ImGui::InputText("Audio URL", url, sizeof(url)), ImGui::CalcItemWidth());
        else {
            if (lit(ImGui::Button("Browse"))) browse(false);
            ImGui::SameLine();
            ImGui::TextUnformatted(picked.empty() ? "No file chosen" : utils::string::pathToString(picked.filename()).c_str());
        }
        if (lit(ImGui::Button("Publish to INDEX"))) web::openLinkInBrowser("https://jukebox-plus-nonglib.bolt.host/");
        ImGui::Spacing();
        if (lit(ImGui::Button("Cancel"))) importing = false;
        ImGui::SameLine();
        if (!lit(ImGui::Button("Add song"))) return;
        if (!name[0] || !artist[0]) return say("Enter a song and artist name");
        if (hosted) {
            if (!std::string(url).starts_with("https://")) return say("Enter an https link");
            download(url, name, artist, level, offset);
        } else {
            if (picked.empty()) return say("Select an audio file first");
            auto file = newName("") + utils::string::pathToString(picked.extension());
            std::error_code e;
            fs::copy_file(picked, songDir() / file, e);
            if (e) return say("Couldn't copy that file");
            saveSong(name, artist, level, offset, file);
        }
        name[0] = artist[0] = level[0] = url[0] = 0;
        offset = 0;
        picked.clear();
        importing = false;
        wantTab = 1;
    }

    static bool tab(char const* label, int id) {
        return lit(ImGui::BeginTabItem(label, nullptr, wantTab == id ? ImGuiTabItemFlags_SetSelected : 0));
    }
    static bool card(char const* title, std::string const& sub, int id) {
        ImGui::PushID(id);
        bool open = ImGui::BeginChild("card", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
        ImGui::TextUnformatted(title);
        ImGui::TextDisabled("%s", sub.c_str());
        return open;
    }
    static void endCard() {
        ImGui::EndChild();
        glow();
        ImGui::PopID();
    }

    static void draw() {
        auto screen = ImGui::GetIO().DisplaySize;
        ImGui::SetNextWindowPos(ImVec2(screen.x * .5f, screen.y * .5f), ImGuiCond_Always, ImVec2(.5f, .5f));
        ImGui::SetNextWindowSize(ImVec2(screen.x * .75f, screen.y * .85f));
        bool open = true;
        ImGui::Begin("JUKEBOX+  |  NONG MUSIC MANAGER", &open, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove);
        ImGui::SetWindowFontScale(std::max(1.f, screen.y / 800.f));

        // Esc, Delete or Backspace closes the menu, unless a text box is in use
        if (!ImGui::GetIO().WantTextInput && (ImGui::IsKeyPressed(ImGuiKey_Escape, false)
            || ImGui::IsKeyPressed(ImGuiKey_Delete, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false))) open = false;

        // soft purple glow around the window
        auto pos = ImGui::GetWindowPos();
        auto size = ImGui::GetWindowSize();
        for (int i = 1; i <= 14; i++) {
            float g = i * 1.5f;
            ImGui::GetBackgroundDrawList()->AddRect(ImVec2(pos.x - g, pos.y - g), ImVec2(pos.x + size.x + g, pos.y + size.y + g),
                IM_COL32(139, 92, 246, (15 - i) * 4), 16.f + g, 0, 2.f);
        }

        if (lit(ImGui::Button("Discord"))) web::openLinkInBrowser("https://discord.gg/fM8ka7Dwu");
        ImGui::SameLine();
        if (lit(ImGui::Button("Settings"))) { wantTab = 3; importing = false; }
        ImGui::SameLine();
        if (lit(ImGui::Button("+ Import song"))) importing = true;
        ImGui::TextColored(ImVec4(.77f, .71f, .99f, 1.f), "GEOMETRY DASH MUSIC HUB");
        ImGui::TextUnformatted("Your soundtrack, organized.");
        ImGui::Separator();

        if (importing) drawImport();
        else if (ImGui::BeginTabBar("tabs")) {
            auto songs = loadSongs();
            auto active = Mod::get()->getSavedValue<std::string>(activeKey(songID));
            int id = 0;
            if (tab("Full NONG Library", 0)) {
                lit(ImGui::InputTextWithHint("##search", "Search songs or artists...", search, sizeof(search)), ImGui::CalcItemWidth());
                if (entries.empty()) ImGui::TextUnformatted("Turn on an index in Settings, or import a song.");
                auto query = utils::string::toLower(std::string(search));
                for (auto& e : entries) {
                    if (id >= 50) break;
                    if (utils::string::toLower(e.name + " " + e.artist).find(query) == std::string::npos) continue;
                    if (card(e.name.c_str(), e.artist, id++)) {
                        if (lit(ImGui::Button("+ Store"))) download(e.url, e.name, e.artist, "", e.offset);
                    }
                    endCard();
                }
                ImGui::EndTabItem();
            }
            if (tab("Stored NONGs", 1)) {
                std::string removing;
                bool saving = false;
                if (!confirmAll) {
                    if (!songs.size()) ImGui::BeginDisabled();
                    if (lit(ImGui::Button("Remove all"))) confirmAll = true;
                    if (!songs.size()) ImGui::EndDisabled();
                } else {
                    ImGui::TextUnformatted("Are you sure? This deletes every stored song.");
                    if (lit(ImGui::Button("Yes, remove all"))) {
                        for (auto& song : songs) removeSong(str(song, "file"));
                        confirmAll = false;
                    }
                    ImGui::SameLine();
                    if (lit(ImGui::Button("No"))) confirmAll = false;
                }
                lit(ImGui::InputTextWithHint("##stored", "Search stored songs...", storedSearch, sizeof(storedSearch)), ImGui::CalcItemWidth());
                auto wanted = utils::string::toLower(std::string(storedSearch));
                for (auto& song : songs) {
                    auto file = str(song, "file"), title = str(song, "name"), where = str(song, "level");
                    auto sub = str(song, "artist", "Unknown") + (where.empty() ? "" : " - " + where);
                    if (utils::string::toLower(title + " " + sub).find(wanted) == std::string::npos) continue;
                    int ms = static_cast<int>(song["offset"].asInt().unwrapOr(0));
                    if (card(title.c_str(), sub, id++)) {
                        if (editing == file) {
                            lit(ImGui::InputText("Song name", editName, sizeof(editName)), ImGui::CalcItemWidth());
                            lit(ImGui::InputText("Artist", editArtist, sizeof(editArtist)), ImGui::CalcItemWidth());
                            lit(ImGui::InputText("Level name", editLevel, sizeof(editLevel)), ImGui::CalcItemWidth());
                            lit(ImGui::InputInt("Start offset (ms)", &editOffset), ImGui::CalcItemWidth());
                            if (lit(ImGui::Button("Save"))) saving = true;
                            ImGui::SameLine();
                            if (lit(ImGui::Button("Cancel"))) editing.clear();
                        } else {
                            if (lit(ImGui::Button(file == active ? "Using" : "Use"))) use(file);
                            ImGui::SameLine();
                            if (lit(ImGui::Button(file == playing ? "Stop" : "Preview"))) {
                                if (file == playing) stopPreview();
                                else preview(file, ms);
                            }
                            ImGui::SameLine();
                            if (lit(ImGui::Button("Edit"))) {
                                editing = file;
                                snprintf(editName, sizeof(editName), "%s", title.c_str());
                                snprintf(editArtist, sizeof(editArtist), "%s", str(song, "artist").c_str());
                                snprintf(editLevel, sizeof(editLevel), "%s", where.c_str());
                                editOffset = ms;
                            }
                            ImGui::SameLine();
                            if (lit(ImGui::Button("Remove"))) removing = file;
                        }
                    }
                    endCard();
                }
                if (saving) {
                    auto all = loadSongs();
                    for (auto& song : all) {
                        if (str(song, "file") != editing) continue;
                        if (editName[0]) song["name"] = std::string(editName);
                        if (editArtist[0]) song["artist"] = std::string(editArtist);
                        song["level"] = std::string(editLevel);
                        song["offset"] = editOffset;
                    }
                    Mod::get()->setSavedValue("songs", all);
                    editing.clear();
                    use(Mod::get()->getSavedValue<std::string>(activeKey(songID)));
                }
                if (!removing.empty()) removeSong(removing);
                if (!id) ImGui::TextUnformatted(wanted.empty() ? "No stored NONGs yet." : "No matches.");
                ImGui::EndTabItem();
            }
            if (tab("Current level", 2)) {
                std::string title = "Original level song", by = "Geometry Dash";
                for (auto& song : songs) {
                    if (str(song, "file") == active) { title = str(song, "name"); by = str(song, "artist", "Unknown"); }
                }
                if (card(title.c_str(), by, 0)) {
                    if (lit(ImGui::Button("Original"))) use("");
                }
                endCard();
                ImGui::EndTabItem();
            }
            if (tab("Settings", 3)) {
                lit(ImGui::InputTextWithHint("##link", "https://.../index.json", link, sizeof(link)), ImGui::CalcItemWidth());
                ImGui::SameLine();
                if (lit(ImGui::Button("+ Add URL"))) {
                    std::string from = link;
                    if (!from.starts_with("https://")) say("Enter an https link");
                    else {
                        auto file = newName(".json");
                        addIndex(from, from, file);
                        fetch(from, indexPath(file));
                        link[0] = 0;
                    }
                }
                if (lit(ImGui::Button("Choose JSON file"))) browse(true);
                auto list = loadIndexes();
                for (auto& index : list) {
                    bool on = index["on"].asBool().unwrapOr(false);
                    ImGui::PushID(id++);
                    if (lit(ImGui::Checkbox(str(index, "label").c_str(), &on), ImGui::GetFrameHeight())) {
                        index["on"] = on;
                        Mod::get()->setSavedValue("indexes", list);
                        auto path = indexPath(str(index, "file"));
                        std::error_code e;
                        if (on && !str(index, "url").empty()) fetch(str(index, "url"), path);
                        else loadEntries();
                    }
                    ImGui::PopID();
                }
                ImGui::EndTabItem();
            }
            wantTab = -1;
            ImGui::EndTabBar();
        }
        ImGui::End();
        if (!open) {
            stopPreview();
            editing.clear();
            confirmAll = false;
            ImGuiCocos::get().setVisible(false);
        }
    }

    static void style() {
        auto font = Mod::get()->getResourcesDir() / "VarelaRound-Regular.ttf";
        std::error_code e;
        if (fs::exists(font, e)) {
            ImGui::GetIO().Fonts->AddFontFromFileTTF(utils::string::pathToString(font).c_str(), 21.f);
        }
        auto& s = ImGui::GetStyle();
        s.WindowRounding = 16.f;
        s.ChildRounding = 12.f;
        s.FrameRounding = 9.f;
        s.TabRounding = 9.f;
        s.ChildBorderSize = 1.5f;
        s.FramePadding = ImVec2(12.f, 7.f);
        s.WindowPadding = ImVec2(18.f, 16.f);
        auto c = s.Colors;
        ImVec4 purple(.55f, .36f, .96f, 1.f), dark(.10f, .11f, .16f, 1.f), mid(.16f, .13f, .24f, 1.f);
        c[ImGuiCol_WindowBg] = ImVec4(.043f, .047f, .07f, .98f);
        c[ImGuiCol_ChildBg] = ImVec4(.09f, .098f, .137f, 1.f);
        c[ImGuiCol_Border] = ImVec4(.55f, .36f, .96f, .45f);
        c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = mid;
        c[ImGuiCol_FrameBg] = dark;
        c[ImGuiCol_Button] = c[ImGuiCol_Tab] = mid;
        c[ImGuiCol_ButtonHovered] = c[ImGuiCol_ButtonActive] = c[ImGuiCol_TabHovered] = c[ImGuiCol_TabSelected] = purple;
        c[ImGuiCol_CheckMark] = ImVec4(.56f, .9f, .66f, 1.f);
    }

    static void open(int id) {
        songID = id;
        importing = false;
        wantTab = 0;
        loadEntries();
        ImGuiCocos::get().setVisible(true);
    }
}

$on_mod(Loaded) {
    ImGuiCocos::get().setup(jbmenu::style).draw(jbmenu::draw);
    ImGuiCocos::get().setInputMode(ImGuiCocos::InputMode::Blocking);
    ImGuiCocos::get().setVisible(false);
}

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
            jbmenu::open(songID);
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
