#include "NovaSliceHistory.hpp"

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "MsgDialog.hpp"
#include "PartPlate.hpp"
#include "Plater.hpp"
#include "format.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/Utils.hpp"

#include <boost/filesystem/operations.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>

#include <wx/button.h>
#include <wx/datetime.h>
#include <wx/dialog.h>
#include <wx/listctrl.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/weakref.h>

#include <algorithm>
#include <cctype>
#include <iterator>
#include <set>
#include <sstream>
#include <utility>

namespace fs = boost::filesystem;
using nlohmann::json;

namespace Slic3r { namespace GUI { namespace NovaSliceHistory {

namespace {

// The log keeps this many prints, newest first.
constexpr size_t MAX_LOG_ENTRIES = 1000;

std::function<void()>& changed_callback()
{
    static std::function<void()> callback;
    return callback;
}

void notify_changed()
{
    if (changed_callback())
        changed_callback()();
}

fs::path store_file(const char* name) { return fs::path(data_dir()) / "novaslice" / name; }

json read_json(const fs::path& file, json fallback)
{
    boost::nowide::ifstream in(file.string(), std::ios::binary);
    if (!in)
        return fallback;
    std::stringstream text;
    text << in.rdbuf();
    json value = json::parse(text.str(), nullptr, false);
    return value.is_discarded() || value.type() != fallback.type() ? fallback : value;
}

void write_json(const fs::path& file, const json& value)
{
    boost::system::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    // Written next to the old one, then moved over it, so a crash mid-write leaves the old record.
    const fs::path temp = file.string() + ".tmp";
    {
        boost::nowide::ofstream out(temp.string(), std::ios::binary | std::ios::trunc);
        out << value.dump(1);
        if (!out) {
            BOOST_LOG_TRIVIAL(error) << "NovaSlice: could not write " << temp.string();
            return;
        }
    }
    fs::rename(temp, file, ec);
    if (ec)
        BOOST_LOG_TRIVIAL(error) << "NovaSlice: could not replace " << file.string() << ": " << ec.message();
}

std::string utf8(const fs::path& path) { return into_u8(from_path(path)); }

// The key a file is marked under: its normal form, and on Windows, whose names ignore case, in lower case.
std::string mark_key(const fs::path& file)
{
    std::string key = utf8(fs::path(file).lexically_normal().make_preferred());
#ifdef _WIN32
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return char(std::tolower(c)); });
#endif
    return key;
}

std::string now_text() { return into_u8(wxDateTime::Now().Format("%Y-%m-%d %H:%M")); }

json& marks()
{
    static json loaded = read_json(store_file("library_marks.json"), json::object());
    return loaded;
}

json& log_entries()
{
    static json loaded = read_json(store_file("print_log.json"), json::array());
    return loaded;
}

void save_marks() { write_json(store_file("library_marks.json"), marks()); }
void save_log() { write_json(store_file("print_log.json"), log_entries()); }

json& mark_of(const fs::path& file)
{
    json& entry = marks()[mark_key(file)];
    if (!entry.is_object())
        entry = json::object();
    entry["path"] = utf8(file);
    return entry;
}

void drop_if_unmarked(const fs::path& file)
{
    const auto it = marks().find(mark_key(file));
    if (it != marks().end() && !it->value("favorite", false) && it->value("printed", std::string()).empty())
        marks().erase(it);
}

std::vector<fs::path> marked_files(const char* field)
{
    std::vector<std::pair<std::string, fs::path>> found; // (order key, file)
    for (const auto& [key, entry] : marks().items()) {
        (void) key;
        if (!entry.is_object())
            continue;
        const json& value = entry.value(field, json());
        const bool  marked = value.is_boolean() ? value.get<bool>() : (value.is_string() && !value.get<std::string>().empty());
        if (!marked)
            continue;
        const fs::path file = into_path(from_u8(entry.value("path", std::string())));
        boost::system::error_code ec;
        if (fs::is_regular_file(file, ec))
            found.emplace_back(entry.value(std::string(field) + "_at", std::string()), file);
    }
    std::stable_sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<fs::path> files;
    for (auto& [order, file] : found)
        files.push_back(std::move(file));
    return files;
}

std::string plates_text(const std::vector<PartPlate*>& plates, bool all_plates)
{
    if (all_plates)
        // TRN %1% is how many plates were printed together.
        return format(_u8L("All plates (%1%)"), plates.size());
    if (plates.empty())
        return std::string();
    PartPlate*        plate = plates.front();
    const std::string name  = plate->get_plate_name();
    // TRN %1% is a plate's number, as the Prepare tab shows it.
    const std::string number = format(_u8L("Plate %1%"), plate->get_index() + 1);
    return name.empty() ? number : number + " (" + name + ")";
}

wxString time_text(double seconds) { return seconds > 0. ? from_u8(short_time(get_time_dhms(float(seconds)))) : wxString("-"); }

// ---- the Print Log window ----

class PrintLogDialog : public wxDialog
{
public:
    PrintLogDialog()
        : wxDialog(wxGetApp().mainframe, wxID_ANY, _L("Print Log"), wxDefaultPosition, wxDefaultSize,
                   wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
    {
        m_list = new wxListCtrl(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(900, 420)), wxLC_REPORT | wxLC_SINGLE_SEL);
        const std::pair<wxString, int> columns[] = {{_L("Date"), 130},     {_L("Project"), 200}, {_L("Plates"), 120},
                                                    {_L("Sent with"), 120}, {_L("Printer"), 170}, {_L("Print time"), 90},
                                                    {_L("Filament"), 80},    {_L("Cost"), 70}};
        for (const auto& [title, width] : columns)
            m_list->AppendColumn(title, wxLIST_FORMAT_LEFT, FromDIP(width));
        m_totals = new wxStaticText(this, wxID_ANY, wxEmptyString);
        m_open   = new wxButton(this, wxID_ANY, _L("Open Project"));
        m_open->SetToolTip(_L("Open the project of the selected print. Double-clicking a print does the same."));
        auto* clear = new wxButton(this, wxID_ANY, _L("Clear Log") + dots);
        auto* close = new wxButton(this, wxID_CANCEL, _L("Close"));

        auto* buttons = new wxBoxSizer(wxHORIZONTAL);
        buttons->Add(m_totals, 1, wxALIGN_CENTER_VERTICAL);
        buttons->Add(clear, 0, wxLEFT, FromDIP(8));
        buttons->Add(m_open, 0, wxLEFT, FromDIP(8));
        buttons->Add(close, 0, wxLEFT, FromDIP(8));
        auto* sizer = new wxBoxSizer(wxVERTICAL);
        sizer->Add(m_list, 1, wxEXPAND | wxALL, FromDIP(10));
        sizer->Add(buttons, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(10));
        SetSizerAndFit(sizer);
        SetEscapeId(wxID_CANCEL);

        m_list->Bind(wxEVT_LIST_ITEM_SELECTED, [this](wxListEvent&) { update_buttons(); });
        m_list->Bind(wxEVT_LIST_ITEM_DESELECTED, [this](wxListEvent&) { update_buttons(); });
        m_list->Bind(wxEVT_LIST_ITEM_ACTIVATED, [this](wxListEvent&) { open_selected(); });
        m_open->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { open_selected(); });
        clear->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            MessageDialog question(this, _L("Remove every print from the log? This can't be undone."), _L("Clear Log"), wxYES_NO | wxICON_WARNING);
            question.SetButtonLabel(wxID_YES, _L("Clear Log"));
            if (question.ShowModal() == wxID_YES)
                clear_print_log();
        });
        close->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Hide(); });
        Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent&) { Hide(); });
        wxGetApp().UpdateDlgDarkUI(this);
        refresh();
    }

    void refresh()
    {
        m_entries = print_log();
        m_list->Freeze();
        m_list->DeleteAllItems();
        double seconds = 0., grams = 0., cost = 0.;
        for (size_t i = 0; i < m_entries.size(); ++i) {
            const PrintEntry& entry = m_entries[i];
            const long        row   = m_list->InsertItem(long(i), from_u8(entry.when));
            m_list->SetItem(row, 1, from_u8(entry.project));
            m_list->SetItem(row, 2, from_u8(entry.plates));
            m_list->SetItem(row, 3, from_u8(entry.method));
            m_list->SetItem(row, 4, from_u8(entry.printer));
            m_list->SetItem(row, 5, time_text(entry.seconds));
            m_list->SetItem(row, 6, entry.grams > 0. ? wxString::Format("%.1f g", entry.grams) : wxString("-"));
            m_list->SetItem(row, 7, entry.cost > 0. ? wxString::Format("%.2f", entry.cost) : wxString("-"));
            seconds += entry.seconds;
            grams += entry.grams;
            cost += entry.cost;
        }
        m_list->Thaw();
        m_totals->SetLabel(m_entries.empty() ? _L("Prints sent from NovaSlice are listed here.") :
                                               // TRN The totals under the Print Log: number of prints, time, filament, cost.
                                               wxString::Format(_L("%d prints, %s, %.1f g of filament, cost %.2f"), int(m_entries.size()),
                                                                time_text(seconds), grams, cost));
        update_buttons();
        Layout();
    }

private:
    const PrintEntry* selected() const
    {
        const long row = m_list->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
        return row >= 0 && size_t(row) < m_entries.size() ? &m_entries[size_t(row)] : nullptr;
    }

    void update_buttons()
    {
        const PrintEntry*         entry = selected();
        boost::system::error_code ec;
        m_open->Enable(entry != nullptr && fs::is_regular_file(into_path(from_u8(entry->project_file)), ec));
    }

    void open_selected()
    {
        const PrintEntry* entry = selected();
        if (entry == nullptr)
            return;
        const wxString            file = from_u8(entry->project_file);
        boost::system::error_code ec;
        if (!fs::is_regular_file(into_path(file), ec)) {
            show_error(this, _L("The project of this print is no longer on the disk."));
            return;
        }
        Hide();
        wxGetApp().CallAfter([file]() {
            if (!wxGetApp().can_load_project())
                return;
            wxGetApp().mainframe->select_tab(TAB_ID_PREPARE);
            wxGetApp().plater()->load_project(file);
        });
    }

    wxListCtrl*             m_list   = nullptr;
    wxStaticText*           m_totals = nullptr;
    wxButton*               m_open   = nullptr;
    std::vector<PrintEntry> m_entries;
};

wxWeakRef<PrintLogDialog>& print_log_dialog()
{
    static wxWeakRef<PrintLogDialog> dialog;
    return dialog;
}

} // namespace

// ---- marks ----

bool is_favorite(const fs::path& file)
{
    const auto it = marks().find(mark_key(file));
    return it != marks().end() && it->is_object() && it->value("favorite", false);
}

void set_favorite(const fs::path& file, bool favorite)
{
    json& entry           = mark_of(file);
    entry["favorite"]     = favorite;
    entry["favorite_at"]  = favorite ? now_text() : std::string();
    drop_if_unmarked(file);
    save_marks();
    notify_changed();
}

std::string printed_on(const fs::path& file)
{
    const auto it = marks().find(mark_key(file));
    return it != marks().end() && it->is_object() ? it->value("printed", std::string()) : std::string();
}

void set_printed(const fs::path& file, bool printed)
{
    json& entry         = mark_of(file);
    entry["printed"]    = printed ? now_text() : std::string();
    entry["printed_at"] = entry["printed"];
    drop_if_unmarked(file);
    save_marks();
    notify_changed();
}

std::vector<fs::path> favorites() { return marked_files("favorite"); }
std::vector<fs::path> printed() { return marked_files("printed"); }

// ---- print log ----

void record_print(const std::string& method, bool all_plates)
{
    Plater* plater = wxGetApp().plater();
    if (plater == nullptr)
        return;
    PartPlateList&          list = plater->get_partplate_list();
    std::vector<PartPlate*> plates;
    if (all_plates) {
        for (int i = 0; i < list.get_plate_count(); ++i)
            if (PartPlate* plate = list.get_plate(i); plate != nullptr && plate->is_slice_result_valid())
                plates.push_back(plate);
    } else if (PartPlate* plate = list.get_curr_plate(); plate != nullptr)
        plates.push_back(plate);

    PrintEntry entry;
    entry.when    = now_text();
    entry.project = into_u8(plater->get_project_name());
    entry.method  = method;
    entry.plates  = plates_text(plates, all_plates);
    if (const PresetBundle* bundle = wxGetApp().preset_bundle; bundle != nullptr)
        entry.printer = bundle->printers.get_edited_preset().name;

    std::set<std::string> sources;
    for (PartPlate* plate : plates) {
        if (const GCodeProcessorResult* result = plate->get_slice_result(); result != nullptr)
            entry.seconds += result->print_statistics.modes[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal)].time;
        if (Print* print = plate->fff_print(); print != nullptr) {
            entry.grams += print->print_statistics().total_weight;
            entry.cost += print->print_statistics().total_cost;
        }
        for (const ModelObject* object : plate->get_objects_on_this_plate())
            if (object != nullptr && !object->input_file.empty())
                sources.insert(object->input_file);
    }

    // The project as it was printed: its own file when that is saved, else a copy kept in Project History.
    fs::path project = into_path(plater->get_project_filename(".3mf"));
    boost::system::error_code ec;
    if (project.empty() || plater->is_project_dirty() || !fs::is_regular_file(project, ec))
        project = plater->keep_copy_in_project_history();
    entry.project_file = utf8(project);

    json item = {{"when", entry.when},       {"project", entry.project}, {"project_file", entry.project_file},
                 {"plates", entry.plates},   {"method", entry.method},   {"printer", entry.printer},
                 {"seconds", entry.seconds}, {"grams", entry.grams},     {"cost", entry.cost}};
    log_entries().insert(log_entries().begin(), std::move(item));
    if (log_entries().size() > MAX_LOG_ENTRIES)
        log_entries().erase(log_entries().begin() + MAX_LOG_ENTRIES, log_entries().end());
    save_log();

    // The models it was made from count as printed; the Model Library shows the mark.
    const std::string printed_now = now_text();
    for (const std::string& source : sources) {
        const fs::path file = into_path(from_u8(source));
        if (!fs::is_regular_file(file, ec))
            continue;
        json& mark          = mark_of(file);
        mark["printed"]     = printed_now;
        mark["printed_at"]  = printed_now;
    }
    if (!sources.empty())
        save_marks();

    if (PrintLogDialog* dialog = print_log_dialog().get(); dialog != nullptr)
        dialog->refresh();
    notify_changed();
}

std::vector<PrintEntry> print_log()
{
    std::vector<PrintEntry> entries;
    for (const json& item : log_entries()) {
        if (!item.is_object())
            continue;
        PrintEntry entry;
        entry.when         = item.value("when", std::string());
        entry.project      = item.value("project", std::string());
        entry.project_file = item.value("project_file", std::string());
        entry.plates       = item.value("plates", std::string());
        entry.method       = item.value("method", std::string());
        entry.printer      = item.value("printer", std::string());
        entry.seconds      = item.value("seconds", 0.);
        entry.grams        = item.value("grams", 0.);
        entry.cost         = item.value("cost", 0.);
        entries.push_back(std::move(entry));
    }
    return entries;
}

void clear_print_log()
{
    log_entries() = json::array();
    save_log();
    if (PrintLogDialog* dialog = print_log_dialog().get(); dialog != nullptr)
        dialog->refresh();
    notify_changed();
}

std::vector<fs::path> recent_projects(size_t count)
{
    std::vector<fs::path> projects;
    std::set<std::string> seen;
    for (const PrintEntry& entry : print_log()) {
        if (projects.size() >= count)
            break;
        if (entry.project_file.empty() || !seen.insert(entry.project_file).second)
            continue;
        const fs::path            file = into_path(from_u8(entry.project_file));
        boost::system::error_code ec;
        if (fs::is_regular_file(file, ec))
            projects.push_back(file);
    }
    return projects;
}

void set_changed_callback(std::function<void()> callback) { changed_callback() = std::move(callback); }

void show_print_log()
{
    if (print_log_dialog().get() == nullptr)
        print_log_dialog() = new PrintLogDialog();
    PrintLogDialog* dialog = print_log_dialog().get();
    dialog->refresh();
    dialog->Show();
    dialog->Raise();
}

}}} // namespace Slic3r::GUI::NovaSliceHistory
