#include "screens/pages.h"

#include "core/text.h"
#include "ui/text_field.h"
#include "ui/widgets.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <memory>

namespace ciniva {

using namespace ui;
using nlohmann::json;

namespace {

constexpr float kPad = 32;

std::string str(const json& j, const char* key) {
    auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::optional<int> num(const json& j, const char* key) {
    auto it = j.find(key);
    if (it != j.end() && it->is_number()) return it->get<int>();
    return std::nullopt;
}

std::string with_year(const std::string& title, std::optional<int> year) {
    return year ? title + " (" + std::to_string(*year) + ")" : title;
}

std::string episode_code(int season, int episode) {
    char buf[24];
    std::snprintf(buf, sizeof buf, "S%02dE%02d", season, episode);
    return buf;
}

struct LibraryFile {
    int id = 0;
    std::string path, name, folder, kind;
    std::string match;
    std::string guess;
    bool manual = false;
    bool is_movie = false;
    std::string hint_title;
    std::optional<int> hint_year;
    int season = 1;
    int episode = 1;

    bool needs_match() const { return kind == "unmatched" || kind == "pending"; }

    static LibraryFile parse(const json& j) {
        LibraryFile f;
        f.id = num(j, "id").value_or(0);
        f.path = str(j, "path");
        auto slash = f.path.find_last_of("/\\");
        f.name = slash == std::string::npos ? f.path : f.path.substr(slash + 1);
        f.folder = slash == std::string::npos ? std::string() : f.path.substr(0, slash);
        f.kind = str(j, "kind");
        if (auto m = j.find("manual"); m != j.end()) f.manual = m->is_boolean() ? m->get<bool>() : m->is_number() && m->get<int>() != 0;

        const json* g = nullptr;
        if (auto it = j.find("guess"); it != j.end() && it->is_object()) g = &*it;
        if (g) {
            std::string gk = str(*g, "kind");
            if (gk == "movie") {
                f.guess = "Movie \xC2\xB7 " + with_year(str(*g, "title"), num(*g, "year"));
                f.is_movie = true;
                f.hint_title = str(*g, "title");
            } else {
                f.guess = "Show \xC2\xB7 " + str(*g, "show");
                if (auto s = num(*g, "season")) {
                    f.guess += " \xC2\xB7 S" + std::to_string(*s);
                    f.season = *s;
                }
                if (auto eps = g->find("episodes"); eps != g->end() && eps->is_array() && !eps->empty() && eps->front().is_number()) {
                    f.episode = eps->front().get<int>();
                    f.guess += " E" + std::to_string(f.episode);
                }
                if (gk == "dated_episode") f.guess += " \xC2\xB7 " + str(*g, "date");
                f.hint_title = str(*g, "show");
            }
            f.hint_year = num(*g, "year");
        }

        if (auto m = j.find("movie"); m != j.end() && m->is_object()) {
            f.is_movie = true;
            f.hint_title = str(*m, "title");
            f.hint_year = num(*m, "year");
            f.match = "Movie \xC2\xB7 " + with_year(f.hint_title, f.hint_year);
        } else if (auto e = j.find("episodes"); e != j.end() && e->is_array() && !e->empty() && e->front().is_object()) {
            const json& first = e->front();
            f.is_movie = false;
            f.hint_title = str(first, "show");
            f.hint_year = num(first, "year");
            f.season = num(first, "season").value_or(1);
            f.episode = num(first, "episode").value_or(1);
            std::string codes;
            for (auto& ep : *e) {
                if (!codes.empty()) codes += ", ";
                codes += episode_code(num(ep, "season").value_or(0), num(ep, "episode").value_or(0));
            }
            f.match = f.hint_title + " \xC2\xB7 " + codes;
            std::string title = str(first, "title");
            if (e->size() == 1 && !title.empty()) f.match += " \xE2\x80\x94 " + title;
        }
        return f;
    }
};

std::string short_folder(const std::string& folder) {
    if (folder.rfind("/media/", 0) == 0) return folder.substr(7);
    return folder.empty() ? "/" : folder;
}

bool icontains(const std::string& hay, const std::string& needle) {
    if (needle.empty()) return true;
    auto it = std::search(hay.begin(), hay.end(), needle.begin(), needle.end(),
                          [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
    return it != hay.end();
}

float title_x(const Rect& r, bool back) { return r.left + kPad + (back ? 48 : 0); }

void segment(Ui& ui, std::string_view key, float x, float y, const std::vector<std::string>& labels, int selected,
             const std::function<void(int)>& fn) {
    float total = 0;
    for (auto& l : labels) total += ui.measure(l, Font::SmallBold).width + 28;
    ui.fill_round(rect(x - 3, y - 3, total + 6, 34), 9, {0, 0, 0, 0.25f});
    for (size_t i = 0; i < labels.size(); ++i) {
        float w = ui.measure(labels[i], Font::SmallBold).width + 28;
        Rect r = rect(x, y, w, 28);
        bool on = static_cast<int>(i) == selected;
        int index = static_cast<int>(i);
        auto st = ui.region(make_id(key, index), r, [fn, index] { fn(index); });
        if (on || st.hover) ui.fill_round(r, 7, on ? theme::accent : Color{1, 1, 1, 0.08f});
        ui.text(labels[i], r, {Font::SmallBold, on ? theme::accent_text : theme::text, Align::Center});
        if (st.focused) ui.focus_ring(r, 7);
        x += w;
    }
}

class MatchPage : public Page {
public:
    MatchPage(Nav nav, std::vector<LibraryFile> files) : Page(nav), files_(std::move(files)) {
        movie_ = !files_.empty() && files_.front().is_movie;
        TextField::Options o;
        o.placeholder = L"Title";
        o.on_submit = [this] { search(); };
        title_.create(nav_.hwnd, o);
        TextField::Options y;
        y.placeholder = L"Year";
        y.on_submit = [this] { search(); };
        year_.create(nav_.hwnd, y);
        if (!files_.empty()) {
            title_.set_text(widen(files_.front().hint_title));
            if (files_.front().hint_year) year_.set_text(std::to_wstring(*files_.front().hint_year));
        }
        loaded_ = true;
        if (!files_.empty() && !files_.front().hint_title.empty()) search();
    }

    std::string title() const override { return "match"; }
    void load() override {}
    void on_hide() override {
        title_.hide();
        year_.hide();
    }

protected:
    void search() {
        std::string q = trim(title_.text_utf8());
        if (q.empty()) return;
        Query query = {{"q", q}, {"kind", movie_ ? "movie" : "tv"}};
        std::string year = trim(year_.text_utf8());
        if (!year.empty() && std::all_of(year.begin(), year.end(), [](char c) { return c >= '0' && c <= '9'; })) {
            query.push_back({"year", year});
        }
        searching_ = true;
        search_error_.clear();
        int gen = ++search_gen_;
        auto alive = token();
        model().call([query](const Client& c) { return c.send("GET", "/tmdb/search", query); },
                     [this, alive, gen](Result<json> r) {
                         if (alive.expired() || gen != search_gen_) return;
                         searching_ = false;
                         hits_.clear();
                         selected_ = -1;
                         if (!r.ok()) {
                             search_error_ = r.error.message;
                             return;
                         }
                         if (!r.value->is_array()) return;
                         for (auto& h : *r.value) {
                             hits_.push_back({num(h, "id").value_or(0), str(h, "title"), num(h, "year"),
                                              h.contains("poster_path") && h["poster_path"].is_string()
                                                  ? std::optional<std::string>(h["poster_path"].get<std::string>())
                                                  : std::nullopt,
                                              str(h, "overview")});
                         }
                         if (!hits_.empty()) selected_ = hits_.front().id;
                     });
    }

    void submit() {
        if (selected_ < 0 || busy_) return;
        busy_ = true;
        json jobs = json::array();
        for (auto& f : files_) {
            json body = {{"kind", movie_ ? "movie" : "tv"}, {"tmdb_id", selected_}};
            if (!movie_) {
                body["season"] = f.season;
                body["episode"] = f.episode;
            }
            jobs.push_back({{"id", f.id}, {"name", f.name}, {"body", body}});
        }
        auto alive = token();
        model().call(
            [jobs](const Client& c) -> Result<json> {
                json failed = json::array();
                for (auto& job : jobs) {
                    auto r = c.send("POST", "/files/" + std::to_string(job["id"].get<int>()) + "/match", {}, &job["body"]);
                    if (!r.ok()) {
                        if (r.error.unauthorized()) return Result<json>::fail(r.error);
                        failed.push_back(job["name"].get<std::string>() + ": " + r.error.message);
                    } else if (r.value->is_object() && !r.value->value("matched", true)) {
                        failed.push_back(job["name"].get<std::string>() + ": not found on TMDB");
                    }
                }
                return {failed, {}};
            },
            [this, alive](Result<json> r) {
                if (alive.expired()) return;
                busy_ = false;
                if (!r.ok()) {
                    model().toast(r.error.message, Tone::Error);
                    return;
                }
                size_t failed = r.value->size();
                size_t done = files_.size() - failed;
                if (failed == 0) {
                    model().toast(done == 1 ? "Matched" : "Matched " + std::to_string(done) + " files", Tone::Success);
                    ++model().library_version;
                    nav_.back();
                    return;
                }
                failures_.clear();
                for (auto& f : *r.value) failures_.push_back(f.get<std::string>());
                if (done > 0) ++model().library_version;
            });
    }

    void number_in_order() {
        if (files_.empty()) return;
        int s = files_.front().season, e = files_.front().episode;
        for (auto& f : files_) {
            f.season = s;
            f.episode = e++;
        }
    }

    float paint_content(Ui& ui, const Rect& r, float y) override {
        y += 28;
        float x = title_x(r, show_back);
        std::string head = files_.size() == 1 ? "Match \xE2\x80\x9C" + files_.front().name + "\xE2\x80\x9D"
                                              : "Match " + std::to_string(files_.size()) + " files";
        ui.text(head, rect(x, y, r.right - kPad - x, 36), {Font::Title, theme::text, Align::Leading, false, true, 1});
        y += 60;

        float lx = r.left + kPad;
        segment(ui, "match.kind", lx, y, {"Movie", "Show"}, movie_ ? 0 : 1, [this](int i) {
            bool m = i == 0;
            if (m == movie_) return;
            movie_ = m;
            search();
        });
        y += 46;

        float fw = std::min(420.0f, r.right - kPad - lx - 230);
        title_.paint(ui, rect(lx, y, fw, 36), !busy_);
        year_.paint(ui, rect(lx + fw + 10, y, 90, 36), !busy_);
        widgets::button(ui, make_id("match.search"), rect(lx + fw + 110, y, 110, 36), "Search", widgets::Style::Secondary,
                        [this] { search(); }, !busy_, icon::search);
        y += 56;

        if (searching_) {
            widgets::spinner(ui, {lx + 12, y + 14}, 9);
            y += 40;
        } else if (!search_error_.empty()) {
            ui.text(search_error_, rect(lx, y, r.right - kPad - lx, 24), {Font::Body, theme::error});
            y += 36;
        } else if (hits_.empty()) {
            ui.text("Search TMDB for the right title.", rect(lx, y, r.right - kPad - lx, 24), {Font::Body, theme::secondary});
            y += 36;
        }

        float rw = r.right - kPad - lx;
        for (auto& h : hits_) {
            Rect row = rect(lx, y, rw, 84);
            int id = h.id;
            auto st = ui.region(make_id("match.hit", id), row, [this, id] { selected_ = id; });
            bool on = id == selected_;
            if (on || st.hover) ui.fill_round(row, 10, on ? with_alpha(theme::accent, 0.16f) : Color{1, 1, 1, 0.05f});
            if (on) ui.stroke_round(row, 10, theme::accent);
            ui.image(image(h.poster, "w92"), rect(row.left + 10, row.top + 8, 45, 68), 5, 92);
            float tx = row.left + 70;
            ui.text(with_year(h.title, h.year), rect(tx, row.top + 10, rw - 80, 22), {Font::BodyBold});
            if (!h.overview.empty()) {
                ui.text(h.overview, rect(tx, row.top + 34, rw - 80, 40), {Font::Small, theme::secondary, Align::Leading, true, false, 2});
            }
            if (st.focused) ui.focus_ring(row, 10);
            y += 90;
        }
        y += 18;

        if (!movie_) {
            ui.text("Episodes", rect(lx, y, 300, 28), {Font::Heading});
            if (files_.size() > 1) {
                widgets::button(ui, make_id("match.order"), rect(r.right - kPad - 170, y - 2, 170, 32), "Number in order",
                                widgets::Style::Ghost, [this] { number_in_order(); });
            }
            y += 40;
            for (size_t i = 0; i < files_.size(); ++i) {
                auto& f = files_[i];
                Rect row = rect(lx, y, rw, 44);
                if (row.bottom >= r.top && row.top <= r.bottom) {
                    ui.fill_round(row, 8, theme::surface);
                    ui.text(f.name, rect(row.left + 12, row.top, rw - 360, 44), {Font::Body, theme::text, Align::Leading, false, true, 1});
                    float sx = row.right - 330;
                    stepper(ui, "match.s", static_cast<long long>(i), sx, row.top + 7, "Season", f.season, 0);
                    stepper(ui, "match.e", static_cast<long long>(i), sx + 168, row.top + 7, "Ep", f.episode, 1);
                }
                y += 50;
            }
            y += 14;
        }

        for (auto& msg : failures_) {
            ui.text(msg, rect(lx, y, rw, 22), {Font::Small, theme::error});
            y += 24;
        }
        if (!failures_.empty()) y += 10;

        std::string label = busy_ ? "Matching\xE2\x80\xA6" : files_.size() == 1 ? "Match" : "Match " + std::to_string(files_.size()) + " files";
        widgets::button(ui, make_id("match.submit"), rect(lx, y, 200, 40), label, widgets::Style::Primary, [this] { submit(); },
                        selected_ >= 0 && !busy_, icon::check);
        return y + 72;
    }

private:
    struct Hit {
        int id;
        std::string title;
        std::optional<int> year;
        std::optional<std::string> poster;
        std::string overview;
    };

    void stepper(Ui& ui, std::string_view key, long long n, float x, float y, const char* label, int& value, int min) {
        ui.text(label, rect(x, y, 60, 30), {Font::Small, theme::secondary});
        x += 58;
        int* v = &value;
        widgets::icon_button(ui, make_id(std::string(key) + "-", n), rect(x, y, 30, 30), icon::chevron_left,
                             [v, min] { *v = std::max(min, *v - 1); });
        ui.text(std::to_string(value), rect(x + 30, y, 40, 30), {Font::BodyBold, theme::text, Align::Center});
        widgets::icon_button(ui, make_id(std::string(key) + "+", n), rect(x + 70, y, 30, 30), icon::chevron_right,
                             [v] { *v = *v + 1; });
    }

    std::vector<LibraryFile> files_;
    bool movie_ = true;
    TextField title_, year_;
    std::vector<Hit> hits_;
    int selected_ = -1;
    bool searching_ = false;
    int search_gen_ = 0;
    std::string search_error_;
    bool busy_ = false;
    std::vector<std::string> failures_;
};

class FilesPage : public Page {
public:
    explicit FilesPage(Nav nav) : Page(nav) {
        TextField::Options o;
        o.placeholder = L"Filter by name or match";
        o.on_change = [this] { filter_ = filter_field_.text_utf8(); };
        o.on_submit = [this] { SetFocus(nav_.hwnd); };
        filter_field_.create(nav_.hwnd, o);
    }

    std::string title() const override { return "files"; }
    void on_hide() override { filter_field_.hide(); }

    void load() override {
        auto alive = token();
        model().call([](const Client& c) { return c.send("GET", "/files"); }, [this, alive](Result<json> r) {
            if (alive.expired()) return;
            if (!r.ok()) {
                if (files_.empty()) error_ = r.error.message;
                loaded_ = true;
                return;
            }
            files_.clear();
            if (r.value->is_array()) {
                for (auto& j : *r.value) files_.push_back(LibraryFile::parse(j));
            }
            std::stable_sort(files_.begin(), files_.end(), [](const LibraryFile& a, const LibraryFile& b) { return a.path < b.path; });
            error_.clear();
            loaded_ = true;
            if (first_load_) {
                first_load_ = false;
                all_ = std::none_of(files_.begin(), files_.end(), [](const LibraryFile& f) { return f.needs_match(); });
            }
        });
    }

protected:
    float paint_content(Ui& ui, const Rect& r, float y) override {
        y += 28;
        float x = title_x(r, show_back);
        ui.text("Files", rect(x, y, r.right - kPad - x, 36), {Font::Title});
        ui.text("Every file on disk and what it is matched to. Fix a wrong movie or episode here.", rect(x, y + 38, r.right - kPad - x, 20),
                {Font::Body, theme::secondary});
        y += 84;

        size_t pending = static_cast<size_t>(std::count_if(files_.begin(), files_.end(), [](const LibraryFile& f) { return f.needs_match(); }));
        float lx = r.left + kPad;
        segment(ui, "files.tab", lx, y, {"Needs a match (" + std::to_string(pending) + ")", "All files (" + std::to_string(files_.size()) + ")"},
                all_ ? 1 : 0, [this](int i) { all_ = i == 1; });
        float fw = std::min(300.0f, std::max(160.0f, r.right - kPad - lx - 420));
        filter_field_.paint(ui, rect(r.right - kPad - fw, y - 4, fw, 36));
        y += 54;

        std::vector<const LibraryFile*> shown;
        for (auto& f : files_) {
            if (!all_ && !f.needs_match()) continue;
            if (!filter_.empty() && !icontains(f.path, filter_) && !icontains(f.match, filter_)) continue;
            shown.push_back(&f);
        }
        if (shown.empty()) {
            ui.text(all_ ? "No files" : "Everything is matched", rect(r.left, y + 40, width(r), 28),
                    {Font::Heading, theme::secondary, Align::Center});
            return y + 100;
        }

        float rw = r.right - kPad - lx;
        size_t i = 0;
        while (i < shown.size()) {
            const std::string& folder = shown[i]->folder;
            size_t end = i;
            while (end < shown.size() && shown[end]->folder == folder) ++end;

            Rect head = rect(lx, y, rw, 40);
            if (head.bottom >= r.top && head.top <= r.bottom) {
                ui.text(short_folder(folder) + "  \xC2\xB7  " + std::to_string(end - i), rect(lx, y, rw - 170, 40),
                        {Font::SmallBold, theme::secondary, Align::Leading, false, true, 1});
                if (end - i > 1) {
                    std::vector<int> ids;
                    for (size_t k = i; k < end; ++k) ids.push_back(shown[k]->id);
                    widgets::button(ui, make_id("files.folder." + folder), rect(r.right - kPad - 150, y + 4, 150, 32), "Match folder",
                                    widgets::Style::Ghost, [this, ids] { open_match(ids); });
                }
            }
            y += 44;

            for (size_t k = i; k < end; ++k) {
                const LibraryFile& f = *shown[k];
                Rect row = rect(lx, y, rw, 60);
                if (row.bottom >= r.top && row.top <= r.bottom) {
                    ui.fill_round(row, 9, theme::surface);
                    float tw = rw - 180;
                    ui.text(f.name, rect(row.left + 14, row.top + 8, tw, 22), {Font::BodyBold, theme::text, Align::Leading, false, true, 1});
                    std::string line = !f.match.empty() ? f.match : f.guess.empty() ? "Not matched" : "Not matched \xC2\xB7 guess: " + f.guess;
                    Color c = !f.match.empty() ? theme::text : theme::tertiary;
                    float lx2 = row.left + 14;
                    if (f.manual) {
                        float cw = widgets::chip_width(ui, "manual");
                        widgets::chip(ui, rect(lx2, row.top + 33, cw, 20), "manual", with_alpha(theme::accent, 0.2f), theme::accent);
                        lx2 += cw + 8;
                    }
                    ui.text(line, rect(lx2, row.top + 32, row.left + 14 + tw - lx2, 22), {Font::Small, c, Align::Leading, false, true, 1});
                    int id = f.id;
                    widgets::button(ui, make_id("files.fix", id), rect(row.right - 140, row.top + 13, 128, 34),
                                    f.match.empty() ? "Match" : "Fix match", f.match.empty() ? widgets::Style::Primary : widgets::Style::Secondary,
                                    [this, id] { open_match({id}); });
                }
                y += 66;
            }
            y += 14;
            i = end;
        }
        return y + 20;
    }

private:
    void open_match(const std::vector<int>& ids) {
        std::vector<LibraryFile> picked;
        for (auto& f : files_) {
            if (std::find(ids.begin(), ids.end(), f.id) != ids.end()) picked.push_back(f);
        }
        if (picked.empty()) return;
        nav_.push(std::make_unique<MatchPage>(nav_, std::move(picked)));
    }

    std::vector<LibraryFile> files_;
    TextField filter_field_;
    std::string filter_;
    bool all_ = false;
    bool first_load_ = true;
};

}

std::unique_ptr<Page> make_files_page(Nav nav) { return std::make_unique<FilesPage>(nav); }

}
