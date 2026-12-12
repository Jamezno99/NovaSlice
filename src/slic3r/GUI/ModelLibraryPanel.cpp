#include "ModelLibraryPanel.hpp"

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "Notebook.hpp"
#include "MakerWorldBrowser.hpp"
#include "NovaSliceHistory.hpp"
#include "Plater.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Format/OBJ.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/miniz_extension.hpp"

#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/system/error_code.hpp>

#include <wx/app.h>
#include <wx/bitmap.h>
#include <wx/button.h>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/dcmemory.h>
#include <wx/dirdlg.h>
#include <wx/dnd.h>
#include <wx/filedlg.h>
#include <wx/image.h>
#include <wx/imaglist.h>
#include <wx/listctrl.h>
#include <wx/log.h>
#include <wx/menu.h>
#include <wx/mstream.h>
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/splitter.h>
#include <wx/srchctrl.h>
#include <wx/stattext.h>
#include <wx/timer.h>
#include <wx/treectrl.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fs = boost::filesystem;

namespace Slic3r { namespace GUI {

namespace {

const char* CONFIG_SECTION = "model_library";

// Files the Plater imports that the library lists. Lowercase.
const std::array<const char*, 7> MODEL_EXTENSIONS = {".stl", ".3mf", ".obj", ".step", ".stp", ".amf", ".svg"};

// A search stops after this many matches, and after walking this many directory entries, so a huge folder tree
// cannot freeze the window.
constexpr size_t MAX_SEARCH_RESULTS = 500;
constexpr size_t MAX_SEARCH_ENTRIES = 50000;
// The thumbnails are drawn from meshes up to this size; a larger file gets the placeholder.
constexpr uintmax_t MAX_MESH_FILE_BYTES = uintmax_t(300) * 1024 * 1024;
// The image list is emptied once it holds this many thumbnails.
constexpr int MAX_CACHED_THUMBNAILS = 3000;

std::string lower_extension(const fs::path& path)
{
    std::string ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return ext;
}

bool is_model_file(const fs::path& path)
{
    const std::string ext = lower_extension(path);
    return std::find(MODEL_EXTENSIONS.begin(), MODEL_EXTENSIONS.end(), ext) != MODEL_EXTENSIONS.end();
}

bool is_hidden(const fs::path& path)
{
    const std::string name = path.filename().string();
    return !name.empty() && name.front() == '.';
}

bool directory_exists(const fs::path& path)
{
    boost::system::error_code ec;
    return fs::is_directory(path, ec);
}

bool file_exists(const fs::path& path)
{
    boost::system::error_code ec;
    return fs::is_regular_file(path, ec);
}

// Sorted by name, ignoring case.
void sort_by_name(std::vector<fs::path>& paths)
{
    std::sort(paths.begin(), paths.end(), [](const fs::path& a, const fs::path& b) {
        return from_path(a.filename()).CmpNoCase(from_path(b.filename())) < 0;
    });
}

std::vector<fs::path> list_directory(const fs::path& dir, bool directories)
{
    std::vector<fs::path> out;
    boost::system::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path& path = it->path();
        if (is_hidden(path))
            continue;
        if (directories ? directory_exists(path) : (file_exists(path) && is_model_file(path)))
            out.push_back(path);
    }
    sort_by_name(out);
    return out;
}

bool has_subdirectories(const fs::path& dir)
{
    boost::system::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (!is_hidden(it->path()) && directory_exists(it->path()))
            return true;
    return false;
}

// ---- thumbnails ------------------------------------------------------------------------------------------------

// A square RGBA thumbnail, filled off the UI thread and turned into a wxBitmap on it.
struct Thumbnail
{
    int                        size = 0;
    std::vector<unsigned char> rgb;
    std::vector<unsigned char> alpha;

    bool ok() const { return size > 0; }
};

Thumbnail thumbnail_from_image(wxImage image, int size)
{
    Thumbnail out;
    if (!image.IsOk() || image.GetWidth() <= 0 || image.GetHeight() <= 0)
        return out;
    if (!image.HasAlpha())
        image.InitAlpha();

    // A slicer's plate image has wide empty margins: keep what is drawn.
    int min_x = image.GetWidth(), min_y = image.GetHeight(), max_x = -1, max_y = -1;
    for (int y = 0; y < image.GetHeight(); ++y)
        for (int x = 0; x < image.GetWidth(); ++x)
            if (image.GetAlpha(x, y) > 8) {
                min_x = std::min(min_x, x);
                min_y = std::min(min_y, y);
                max_x = std::max(max_x, x);
                max_y = std::max(max_y, y);
            }
    if (max_x >= min_x && max_y >= min_y)
        image = image.GetSubImage(wxRect(min_x, min_y, max_x - min_x + 1, max_y - min_y + 1));

    const int    inner = std::max(1, int(size * 0.9));
    const double scale = std::min(double(inner) / image.GetWidth(), double(inner) / image.GetHeight());
    const int    w     = std::max(1, int(std::lround(image.GetWidth() * scale)));
    const int    h     = std::max(1, int(std::lround(image.GetHeight() * scale)));
    image.Rescale(w, h, wxIMAGE_QUALITY_HIGH);

    out.size = size;
    out.rgb.assign(size_t(size) * size * 3, 0);
    out.alpha.assign(size_t(size) * size, 0);
    const int left = (size - w) / 2, top = (size - h) / 2;
    const unsigned char* rgb   = image.GetData();
    const unsigned char* alpha = image.GetAlpha();
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const size_t src = size_t(y) * w + x;
            const size_t dst = size_t(y + top) * size + (x + left);
            std::memcpy(&out.rgb[dst * 3], &rgb[src * 3], 3);
            out.alpha[dst] = alpha != nullptr ? alpha[src] : 255;
        }
    return out;
}

wxImage image_from_thumbnail(const Thumbnail& thumb)
{
    wxImage image(thumb.size, thumb.size, false);
    std::memcpy(image.GetData(), thumb.rgb.data(), thumb.rgb.size());
    image.InitAlpha();
    std::memcpy(image.GetAlpha(), thumb.alpha.data(), thumb.alpha.size());
    return image;
}

// The image a 3MF carries: Bambu Studio's and Orca's plate image, else the 3MF standard thumbnail, else any other
// image in its Metadata folder but the picking masks.
Thumbnail thumbnail_from_3mf(const fs::path& path, int size)
{
    mz_zip_archive zip;
    mz_zip_zero_struct(&zip);
    if (!open_zip_reader(&zip, path.string()))
        return {};

    auto load = [&zip, size](int index) -> Thumbnail {
        size_t bytes = 0;
        void*  data  = mz_zip_reader_extract_to_heap(&zip, mz_uint(index), &bytes, 0);
        if (data == nullptr)
            return {};
        wxImage image;
        {
            wxMemoryInputStream stream(data, bytes);
            wxLogNull           no_log; // a corrupt image is not worth a message box
            image.LoadFile(stream, wxBITMAP_TYPE_PNG);
        }
        mz_free(data);
        return thumbnail_from_image(image, size);
    };

    Thumbnail out;
    for (const char* name : {"Metadata/plate_1.png", "Metadata/thumbnail.png", "Thumbnails/thumbnail.png", "Metadata/top_1.png"}) {
        const int index = mz_zip_reader_locate_file(&zip, name, nullptr, 0);
        if (index >= 0 && (out = load(index)).ok())
            break;
    }
    if (!out.ok()) {
        const mz_uint count = mz_zip_reader_get_num_files(&zip);
        for (mz_uint i = 0; i < count && !out.ok(); ++i) {
            char name[512];
            if (mz_zip_reader_get_filename(&zip, i, name, sizeof(name)) == 0)
                continue;
            const std::string entry = name;
            if (entry.rfind("Metadata/", 0) == 0 && entry.size() > 4 && entry.compare(entry.size() - 4, 4, ".png") == 0 &&
                entry.find("pick_") == std::string::npos)
                out = load(int(i));
        }
    }
    close_zip_reader(&zip);
    return out;
}

// Draws the mesh from the front right and above, as the 3D view opens, flat shaded on a clear background. Drawn at
// twice the size and halved, which smooths the edges.
Thumbnail thumbnail_from_mesh(const indexed_triangle_set& its, int size)
{
    if (its.indices.empty() || its.vertices.empty())
        return {};

    const Vec3d eye   = Vec3d(0.55, -1.0, 0.75).normalized(); // towards the camera
    const Vec3d up    = Vec3d::UnitZ();
    const Vec3d right = up.cross(eye).normalized();
    const Vec3d top   = eye.cross(right);
    const Vec3d light = (eye + Vec3d(-0.3, 0.1, 0.9)).normalized();

    std::vector<Vec3d> projected(its.vertices.size());
    Vec2d              lo(std::numeric_limits<double>::max(), std::numeric_limits<double>::max());
    Vec2d              hi = -lo;
    for (size_t i = 0; i < its.vertices.size(); ++i) {
        const Vec3d v = its.vertices[i].cast<double>();
        projected[i]  = Vec3d(v.dot(right), v.dot(top), v.dot(eye));
        lo            = lo.cwiseMin(projected[i].head<2>());
        hi            = hi.cwiseMax(projected[i].head<2>());
    }
    const double extent = std::max(hi.x() - lo.x(), hi.y() - lo.y());
    if (!(extent > 0.))
        return {};

    const int    big    = size * 2;
    const double scale  = big * 0.88 / extent;
    const Vec2d  center = (lo + hi) * 0.5;
    for (Vec3d& p : projected) {
        p.x() = (p.x() - center.x()) * scale + big * 0.5;
        p.y() = big * 0.5 - (p.y() - center.y()) * scale;
    }

    std::vector<float>         depth(size_t(big) * big, -std::numeric_limits<float>::max());
    std::vector<unsigned char> shade(size_t(big) * big, 0);
    std::vector<unsigned char> covered(size_t(big) * big, 0);

    for (const auto& face : its.indices) {
        const Vec3d& a = projected[face(0)];
        const Vec3d& b = projected[face(1)];
        const Vec3d& c = projected[face(2)];
        const double area = (b.x() - a.x()) * (c.y() - a.y()) - (b.y() - a.y()) * (c.x() - a.x());
        if (std::abs(area) < 1e-12)
            continue;

        const Vec3d normal = (its.vertices[face(1)] - its.vertices[face(0)]).cast<double>()
                                 .cross((its.vertices[face(2)] - its.vertices[face(0)]).cast<double>());
        const double length = normal.norm();
        if (!(length > 0.))
            continue;
        // Both sides lit: the normals of a downloaded mesh cannot be trusted.
        const double        lambert = std::abs(normal.dot(light)) / length;
        const unsigned char value   = (unsigned char) std::clamp(int(255. * (0.3 + 0.7 * lambert)), 0, 255);

        const int x0 = std::max(0, int(std::floor(std::min({a.x(), b.x(), c.x()}))));
        const int x1 = std::min(big - 1, int(std::ceil(std::max({a.x(), b.x(), c.x()}))));
        const int y0 = std::max(0, int(std::floor(std::min({a.y(), b.y(), c.y()}))));
        const int y1 = std::min(big - 1, int(std::ceil(std::max({a.y(), b.y(), c.y()}))));
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const double px = x + 0.5, py = y + 0.5;
                const double w0 = ((b.x() - px) * (c.y() - py) - (b.y() - py) * (c.x() - px)) / area;
                const double w1 = ((c.x() - px) * (a.y() - py) - (c.y() - py) * (a.x() - px)) / area;
                const double w2 = 1. - w0 - w1;
                if (w0 < 0. || w1 < 0. || w2 < 0.)
                    continue;
                const float  z   = float(w0 * a.z() + w1 * b.z() + w2 * c.z());
                const size_t pix = size_t(y) * big + x;
                if (z > depth[pix]) {
                    depth[pix]   = z;
                    shade[pix]   = value;
                    covered[pix] = 1;
                }
            }
    }

    // The model's colour: the teal of the Orca interface, lightened.
    const std::array<double, 3> base = {0.42, 0.80, 0.75};

    Thumbnail out;
    out.size = size;
    out.rgb.assign(size_t(size) * size * 3, 0);
    out.alpha.assign(size_t(size) * size, 0);
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            double sum = 0.;
            int    hits = 0;
            for (int dy = 0; dy < 2; ++dy)
                for (int dx = 0; dx < 2; ++dx) {
                    const size_t pix = size_t(2 * y + dy) * big + (2 * x + dx);
                    if (covered[pix]) {
                        sum += shade[pix];
                        ++hits;
                    }
                }
            if (hits == 0)
                continue;
            const size_t dst = size_t(y) * size + x;
            const double v   = sum / hits;
            for (int ch = 0; ch < 3; ++ch)
                out.rgb[dst * 3 + ch] = (unsigned char) std::clamp(int(v * base[ch] + 0.5), 0, 255);
            out.alpha[dst] = (unsigned char) (255 * hits / 4);
        }
    return out;
}

Thumbnail make_thumbnail(const fs::path& path, int size)
{
    try {
        const std::string ext = lower_extension(path);
        if (ext == ".3mf")
            return thumbnail_from_3mf(path, size);
        if (ext != ".stl" && ext != ".obj")
            return {};
        boost::system::error_code ec;
        const uintmax_t           bytes = fs::file_size(path, ec);
        if (ec || bytes > MAX_MESH_FILE_BYTES)
            return {};
        TriangleMesh mesh;
        if (ext == ".stl") {
            if (!mesh.ReadSTLFile(path.string().c_str(), false))
                return {};
        } else {
            ObjInfo     info;
            std::string message;
            if (!load_obj(path.string().c_str(), &mesh, info, message))
                return {};
        }
        return thumbnail_from_mesh(mesh.its, size);
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(warning) << "Model Library: no thumbnail for " << path.string() << ": " << ex.what();
    } catch (...) {
        BOOST_LOG_TRIVIAL(warning) << "Model Library: no thumbnail for " << path.string();
    }
    return {};
}

// The thumbnail's file in the disk cache, named from the model's path, size and modification time, so a changed
// model gets a new one.
fs::path cache_file(const fs::path& cache_dir, const fs::path& path, int size)
{
    boost::system::error_code ec;
    const auto                mtime = fs::last_write_time(path, ec);
    const uintmax_t           bytes = fs::file_size(path, ec);
    const std::string key = "v1|" + path.string() + "|" + std::to_string(size) + "|" + std::to_string((long long) mtime) + "|" +
                            std::to_string(bytes);
    char name[32];
    std::snprintf(name, sizeof(name), "%016llx.png", (unsigned long long) std::hash<std::string>{}(key));
    return cache_dir / name;
}

struct ThumbnailJob
{
    fs::path path;
    uint64_t generation = 0;
};

// Shared by the pane and its worker thread, which outlives the pane if a thumbnail is being made when it goes.
struct ThumbnailQueue
{
    std::mutex               mutex;
    std::condition_variable  cv;
    std::deque<ThumbnailJob> jobs;
    uint64_t                 generation = 0;
    bool                     stop       = false;
    int                      size       = 96;
    fs::path                 cache_dir;
    // Read and written on the UI thread only.
    std::function<void(const ThumbnailJob&, const Thumbnail&)> deliver;
};

void thumbnail_worker(std::shared_ptr<ThumbnailQueue> queue)
{
    for (;;) {
        ThumbnailJob job;
        int          size;
        fs::path     cache_dir;
        {
            std::unique_lock<std::mutex> lock(queue->mutex);
            queue->cv.wait(lock, [&queue] { return queue->stop || !queue->jobs.empty(); });
            if (queue->stop)
                return;
            job = std::move(queue->jobs.front());
            queue->jobs.pop_front();
            if (job.generation != queue->generation)
                continue; // the folder was left before its turn came
            size      = queue->size;
            cache_dir = queue->cache_dir;
        }

        Thumbnail      thumb;
        const fs::path cached = cache_file(cache_dir, job.path, size);
        if (file_exists(cached)) {
            wxLogNull no_log;
            wxImage   image;
            if (image.LoadFile(from_path(cached), wxBITMAP_TYPE_PNG) && image.GetWidth() == size && image.GetHeight() == size)
                thumb = thumbnail_from_image(image, size);
        }
        if (!thumb.ok()) {
            thumb = make_thumbnail(job.path, size);
            if (thumb.ok()) {
                boost::system::error_code ec;
                fs::create_directories(cache_dir, ec);
                wxLogNull no_log;
                image_from_thumbnail(thumb).SaveFile(from_path(cached), wxBITMAP_TYPE_PNG);
            }
        }

        if (wxTheApp != nullptr) {
            auto shared = std::make_shared<Thumbnail>(std::move(thumb));
            wxTheApp->CallAfter([queue, job, shared] {
                if (queue->deliver)
                    queue->deliver(job, *shared);
            });
        }
    }
}

struct FolderData : public wxTreeItemData
{
    explicit FolderData(fs::path p) : path(std::move(p)) {}
    fs::path path;
    bool     populated = false;
};

} // namespace

// ---- the pane --------------------------------------------------------------------------------------------------

class ModelLibraryPane : public wxPanel
{
public:
    explicit ModelLibraryPane(wxWindow* parent);
    ~ModelLibraryPane() override;

    // Shows `path`'s folder again when it is the one on screen, and no search is.
    void refresh_if_showing(const fs::path& folder);

private:
    // Asks for the library's folder.
    void choose_root();
    void set_root(const fs::path& root);
    // Selects `file` in the grid, when it is shown there.
    void select_file(const fs::path& file);
    void rebuild_tree(const fs::path& select);
    void populate(const wxTreeItemId& item);
    void select_folder(const fs::path& folder);
    void show_folder(const fs::path& folder);
    void run_search();
    void show_files(std::vector<fs::path> files, const wxString& status);
    void thumbnail_ready(const ThumbnailJob& job, const Thumbnail& thumb);
    void reset_images();
    int  placeholder(const std::string& ext);
    std::vector<fs::path> selected_files() const;
    void add_to_plate(const std::vector<fs::path>& files);
    void update_buttons();
    void show_context_menu();
    void begin_drag();
    // The name a model shows under its thumbnail: a star for a favorite, a check for one printed.
    wxString item_label(const fs::path& file) const;
    // Favorites or printed models from the whole library, in place of a folder.
    void show_collection(bool favorites);
    // The marks changed: the labels, a collection on screen and the recent prints follow.
    void marks_changed();
    // The projects printed last, in the strip above the models.
    void refresh_recent();
    void open_recent(const fs::path& project);
    // Asks for the thumbnails of `files` not in the image list yet.
    void queue_thumbnails(const std::vector<fs::path>& files);

    wxButton*         m_folder_btn  = nullptr;
    wxButton*         m_refresh_btn = nullptr;
    wxButton*         m_makerworld_btn = nullptr;
    wxStaticText*     m_root_label  = nullptr;
    wxSearchCtrl*     m_search      = nullptr;
    wxSplitterWindow* m_splitter    = nullptr;
    wxTreeCtrl*       m_tree        = nullptr;
    wxListCtrl*       m_list        = nullptr;
    wxStaticText*     m_status      = nullptr;
    wxStaticText*     m_title       = nullptr;
    wxButton*         m_add_btn     = nullptr;
    wxButton*         m_favorites_btn = nullptr;
    wxButton*         m_printed_btn   = nullptr;
    wxButton*         m_log_btn       = nullptr;
    wxStaticText*     m_recent_title  = nullptr;
    wxListCtrl*       m_recent        = nullptr;
    wxTimer           m_search_timer;
    // What the grid shows: a folder (or a search), or one of the collections.
    enum class View { Folder, Favorites, Printed };
    View                                 m_view = View::Folder;
    wxString                             m_base_status;
    std::vector<fs::path>                m_recent_files;

    int                                  m_thumb_size = 96;
    fs::path                             m_root;
    fs::path                             m_folder;
    std::vector<fs::path>                m_files;
    std::unordered_map<std::string, int> m_thumb_index;       // model path -> image list index
    std::map<std::string, int>           m_placeholder_index; // extension -> image list index
    std::shared_ptr<ThumbnailQueue>      m_queue;
};

ModelLibraryPane::ModelLibraryPane(wxWindow* parent)
    : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL)
    , m_search_timer(this)
{
    // A page of its own: folders and search on the left, the models large on the right.
    m_thumb_size = FromDIP(128);
    const int margin = FromDIP(8);

    m_splitter = new wxSplitterWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxSP_LIVE_UPDATE | wxSP_NOBORDER);
    m_splitter->SetMinimumPaneSize(FromDIP(200));
    m_splitter->SetSashGravity(0.);
    auto* left  = new wxPanel(m_splitter);
    auto* right = new wxPanel(m_splitter);

    auto* buttons = new wxBoxSizer(wxHORIZONTAL);
    m_folder_btn  = new wxButton(left, wxID_ANY, _L("Choose Folder") + dots);
    m_refresh_btn = new wxButton(left, wxID_ANY, _L("Refresh"));
    m_folder_btn->SetToolTip(_L("Choose the folder that holds your models"));
    m_refresh_btn->SetToolTip(_L("Read the folders again, for models added or changed outside NovaSlice"));
    buttons->Add(m_folder_btn, 1, wxRIGHT, FromDIP(4));
    buttons->Add(m_refresh_btn, 0);
    m_makerworld_btn = new wxButton(left, wxID_ANY, _L("Browse MakerWorld") + dots);
    m_makerworld_btn->SetToolTip(_L("Browse MakerWorld; models you open there are saved in this library's MakerWorld folder"));

    m_root_label = new wxStaticText(left, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_START);
    m_search = new wxSearchCtrl(left, wxID_ANY);
    m_search->ShowCancelButton(true);
    m_search->SetDescriptiveText(_L("Search all models by name"));
    m_tree = new wxTreeCtrl(left, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                            wxTR_DEFAULT_STYLE | wxTR_SINGLE | wxTR_NO_LINES | wxBORDER_NONE);

    // TRN Buttons that show every favorite model, or every model printed, from the whole library.
    m_favorites_btn = new wxButton(left, wxID_ANY, wxString::FromUTF8("\xE2\x98\x85 ") + _L("Favorites"));
    m_printed_btn   = new wxButton(left, wxID_ANY, wxString::FromUTF8("\xE2\x9C\x93 ") + _L("Printed"));
    m_log_btn       = new wxButton(left, wxID_ANY, _L("Print Log") + dots);
    m_favorites_btn->SetToolTip(_L("Show the models you marked as favorites, from the whole library. Right-click a model to mark it."));
    m_printed_btn->SetToolTip(_L("Show the models you have printed, newest first"));
    m_log_btn->SetToolTip(_L("Every print sent from NovaSlice, with its time, filament and cost"));
    auto* collections = new wxBoxSizer(wxHORIZONTAL);
    collections->Add(m_favorites_btn, 1, wxRIGHT, FromDIP(4));
    collections->Add(m_printed_btn, 1, wxRIGHT, FromDIP(4));
    collections->Add(m_log_btn, 1);

    auto* left_sizer = new wxBoxSizer(wxVERTICAL);
    left_sizer->Add(buttons, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, margin);
    left_sizer->Add(m_makerworld_btn, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, margin);
    left_sizer->Add(m_root_label, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, margin);
    left_sizer->Add(m_search, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, margin);
    left_sizer->Add(collections, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, margin);
    left_sizer->Add(m_tree, 1, wxEXPAND | wxALL, margin);
    left->SetSizer(left_sizer);

    m_recent_title = new wxStaticText(right, wxID_ANY, _L("Recent prints"));
    m_recent_title->SetFont(m_recent_title->GetFont().Bold());
    // One row of thumbnails, scrolling sideways.
    m_recent = new wxListCtrl(right, wxID_ANY, wxDefaultPosition, wxSize(-1, m_thumb_size + FromDIP(64)),
                              wxLC_ICON | wxLC_ALIGN_LEFT | wxLC_SINGLE_SEL | wxBORDER_NONE);
    m_recent->SetToolTip(_L("Projects you printed last. Click one to open it."));
    m_title = new wxStaticText(right, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_END);
    m_title->SetFont(m_title->GetFont().Scaled(1.4f).Bold());
    m_list = new wxListCtrl(right, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxLC_ICON | wxLC_AUTOARRANGE | wxBORDER_NONE);

    auto* bottom = new wxBoxSizer(wxHORIZONTAL);
    m_status  = new wxStaticText(right, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_END);
    m_add_btn = new wxButton(right, wxID_ANY, _L("Add to Plate"));
    m_add_btn->SetToolTip(_L("Add the selected models to the current plate, in Prepare. Double-clicking a model does the same."));
    bottom->Add(m_status, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
    bottom->Add(m_add_btn, 0, wxALIGN_CENTER_VERTICAL);

    auto* right_sizer = new wxBoxSizer(wxVERTICAL);
    right_sizer->Add(m_recent_title, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, margin * 2);
    right_sizer->Add(m_recent, 0, wxEXPAND | wxLEFT | wxRIGHT, margin);
    right_sizer->Add(m_title, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, margin * 2);
    right_sizer->Add(m_list, 1, wxEXPAND | wxALL, margin);
    right_sizer->Add(bottom, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, margin * 2);
    right->SetSizer(right_sizer);

    m_splitter->SplitVertically(left, right, FromDIP(300));
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(m_splitter, 1, wxEXPAND);
    SetSizer(sizer);

#ifdef _MSW_DARK_MODE
    // Built after MainFrame gave the windows their dark colours, so it needs its own.
    for (wxWindow* window : std::initializer_list<wxWindow*>{this, left, right, m_tree, m_list, m_recent})
        wxGetApp().UpdateDarkUIWin(window);
#endif

    m_queue            = std::make_shared<ThumbnailQueue>();
    m_queue->size      = m_thumb_size;
    m_queue->cache_dir = fs::path(data_dir()) / "cache" / "model_library";
    m_queue->deliver   = [this](const ThumbnailJob& job, const Thumbnail& thumb) { thumbnail_ready(job, thumb); };
    std::thread(thumbnail_worker, m_queue).detach();
    reset_images();

    m_folder_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { choose_root(); });
    // Files saved or downloaded while another tab was open are listed when the Library tab comes back.
    Bind(wxEVT_SHOW, [this](wxShowEvent& event) {
        event.Skip();
        if (event.IsShown())
            CallAfter([this]() {
                refresh_recent();
                if (m_view != View::Folder)
                    show_collection(m_view == View::Favorites);
                else if (!m_folder.empty() && m_search->GetValue().IsEmpty())
                    show_folder(m_folder);
            });
    });
    m_refresh_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        // Models changed on disk get new cache files; the ones in the image list are dropped. Selecting the folder
        // again clears the search, which is put back.
        const wxString query = m_search->GetValue();
        reset_images();
        rebuild_tree(m_folder);
        if (!query.IsEmpty()) {
            m_search->ChangeValue(query);
            run_search();
        }
    });
    m_add_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { add_to_plate(selected_files()); });
    m_favorites_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { show_collection(true); });
    m_printed_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { show_collection(false); });
    m_log_btn->Bind(wxEVT_BUTTON, [](wxCommandEvent&) { NovaSliceHistory::show_print_log(); });
    m_recent->Bind(wxEVT_LIST_ITEM_SELECTED, [this](wxListEvent& evt) {
        const long row = evt.GetIndex();
        if (row >= 0 && size_t(row) < m_recent_files.size())
            open_recent(m_recent_files[size_t(row)]);
    });
    NovaSliceHistory::set_changed_callback([this]() { marks_changed(); });
    m_makerworld_btn->Bind(wxEVT_BUTTON, [](wxCommandEvent&) { show_makerworld_browser(); });

    m_search->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { m_search_timer.StartOnce(300); });
    m_search->Bind(wxEVT_SEARCHCTRL_SEARCH_BTN, [this](wxCommandEvent&) { run_search(); });
    m_search->Bind(wxEVT_SEARCHCTRL_CANCEL_BTN, [this](wxCommandEvent&) {
        m_search->ChangeValue(wxEmptyString);
        run_search();
    });
    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { run_search(); }, m_search_timer.GetId());

    m_tree->Bind(wxEVT_TREE_ITEM_EXPANDING, [this](wxTreeEvent& evt) { populate(evt.GetItem()); });
    m_tree->Bind(wxEVT_TREE_SEL_CHANGED, [this](wxTreeEvent& evt) {
        const wxTreeItemId item = evt.GetItem();
        if (!item.IsOk() || !m_tree->IsSelected(item))
            return;
        if (auto* data = dynamic_cast<FolderData*>(m_tree->GetItemData(item)); data != nullptr) {
            if (!m_search->GetValue().IsEmpty())
                m_search->ChangeValue(wxEmptyString);
            show_folder(data->path);
        }
    });

    m_list->Bind(wxEVT_LIST_ITEM_ACTIVATED, [this](wxListEvent&) { add_to_plate(selected_files()); });
    m_list->Bind(wxEVT_LIST_ITEM_SELECTED, [this](wxListEvent&) { update_buttons(); });
    m_list->Bind(wxEVT_LIST_ITEM_DESELECTED, [this](wxListEvent&) { update_buttons(); });
    m_list->Bind(wxEVT_LIST_BEGIN_DRAG, [this](wxListEvent&) { begin_drag(); });
    m_list->Bind(wxEVT_CONTEXT_MENU, [this](wxContextMenuEvent&) { show_context_menu(); });

    // The folders from last time, or an invitation to pick one.
    AppConfig*     config = wxGetApp().app_config;
    const fs::path root   = fs::path(config->get(CONFIG_SECTION, "root"));
    const fs::path folder = fs::path(config->get(CONFIG_SECTION, "folder"));
    if (!root.empty() && directory_exists(root)) {
        m_root = root;
        m_root_label->SetLabel(from_path(m_root));
        m_root_label->SetToolTip(from_path(m_root));
        rebuild_tree(folder);
    } else {
        m_title->SetLabel(_L("Model Library"));
        show_files({}, _L("Choose a folder to browse your models."));
    }
    refresh_recent();
}

ModelLibraryPane::~ModelLibraryPane()
{
    {
        std::lock_guard<std::mutex> lock(m_queue->mutex);
        m_queue->stop = true;
        m_queue->jobs.clear();
    }
    m_queue->deliver = nullptr;
    m_queue->cv.notify_all();
    NovaSliceHistory::set_changed_callback(nullptr);
    ModelLibrary::instance().pane_destroyed(this);
}

void ModelLibraryPane::refresh_if_showing(const fs::path& folder)
{
    if (!m_search->GetValue().IsEmpty() || m_view != View::Folder)
        return;
    if (folder == m_folder) {
        show_folder(m_folder);
        return;
    }
    // A new folder under the one on screen (the MakerWorld folder the first time): the tree gets it.
    if (folder.parent_path() == m_folder || folder == m_root / "MakerWorld")
        rebuild_tree(m_folder);
}

void ModelLibraryPane::choose_root()
{
#ifdef __APPLE__
    // macOS's folder picker shows the files in each folder, greyed out, so a folder is chosen as one.
    wxDirDialog dialog(this, _L("Choose the folder that holds your models"), from_path(m_root), wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
    if (dialog.ShowModal() == wxID_OK)
        set_root(into_path(dialog.GetPath()));
#else
    // The Windows and GTK folder pickers hide files, so a folder of models looks empty in them. A file picker shows
    // the models: picking one in the library shows its folder, and picking one elsewhere makes its folder the library.
    wxString models;
    for (const char* ext : MODEL_EXTENSIONS)
        models += (models.IsEmpty() ? "*" : ";*") + wxString(ext);
    // TRN File type filters in the file dialog. %s is the list of extensions, such as *.stl;*.3mf.
    const wxString wildcard = wxString::Format(_L("Models (%s)"), models) + "|" + models + "|" + _L("All files (*.*)") + "|*.*";
    wxFileDialog dialog(this, _L("Open any model in the folder that holds your models"), from_path(m_root), wxEmptyString,
                        wildcard, wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dialog.ShowModal() != wxID_OK)
        return;
    const fs::path picked = into_path(dialog.GetPath());
    const fs::path folder = picked.parent_path();
    boost::system::error_code ec;
    const fs::path            relative = m_root.empty() ? fs::path() : fs::relative(folder, m_root, ec);
    if (!ec && !relative.empty() && relative.begin()->string() != "..") {
        m_search->ChangeValue(wxEmptyString);
        select_folder(folder);
    } else
        set_root(folder);
    // The tree's selection event, which fills the grid, may come later.
    CallAfter([this, picked]() { select_file(picked); });
#endif
}

void ModelLibraryPane::select_file(const fs::path& file)
{
    for (long i = 0; i < long(m_files.size()); ++i) {
        if (m_files[size_t(i)] == file) {
            m_list->SetItemState(i, wxLIST_STATE_SELECTED | wxLIST_STATE_FOCUSED, wxLIST_STATE_SELECTED | wxLIST_STATE_FOCUSED);
            m_list->EnsureVisible(i);
            update_buttons();
            return;
        }
    }
}

void ModelLibraryPane::set_root(const fs::path& root)
{
    m_root = root;
    m_root_label->SetLabel(from_path(m_root));
    m_root_label->SetToolTip(from_path(m_root));
    wxGetApp().app_config->set(CONFIG_SECTION, "root", m_root.string());
    m_search->ChangeValue(wxEmptyString);
    rebuild_tree(m_root);
    Layout();
}

void ModelLibraryPane::rebuild_tree(const fs::path& select)
{
    m_tree->DeleteAllItems();
    if (m_root.empty())
        return;
    const wxTreeItemId root = m_tree->AddRoot(from_path(m_root.filename().empty() ? m_root : m_root.filename()), -1, -1,
                                              new FolderData(m_root));
    if (has_subdirectories(m_root))
        m_tree->SetItemHasChildren(root, true);
    m_tree->Expand(root);
    select_folder(select.empty() || !directory_exists(select) ? m_root : select);
}

void ModelLibraryPane::populate(const wxTreeItemId& item)
{
    auto* data = dynamic_cast<FolderData*>(m_tree->GetItemData(item));
    if (data == nullptr || data->populated)
        return;
    data->populated = true;
    m_tree->DeleteChildren(item);
    for (const fs::path& dir : list_directory(data->path, true)) {
        const wxTreeItemId child = m_tree->AppendItem(item, from_path(dir.filename()), -1, -1, new FolderData(dir));
        if (has_subdirectories(dir))
            m_tree->SetItemHasChildren(child, true);
    }
}

// Opens the tree down to `folder` and selects it, which shows its models; the library's top when `folder` is not in it.
void ModelLibraryPane::select_folder(const fs::path& folder)
{
    wxTreeItemId item = m_tree->GetRootItem();
    if (!item.IsOk())
        return;
    boost::system::error_code ec;
    const fs::path            relative = fs::relative(folder, m_root, ec);
    if (!ec && !relative.empty() && relative.string() != "." && relative.begin()->string() != "..") {
        fs::path current = m_root;
        for (const fs::path& part : relative) {
            current /= part;
            populate(item);
            m_tree->Expand(item);
            wxTreeItemIdValue cookie;
            wxTreeItemId      found;
            for (wxTreeItemId child = m_tree->GetFirstChild(item, cookie); child.IsOk(); child = m_tree->GetNextChild(item, cookie))
                if (auto* data = dynamic_cast<FolderData*>(m_tree->GetItemData(child)); data != nullptr && data->path == current) {
                    found = child;
                    break;
                }
            if (!found.IsOk())
                break;
            item = found;
        }
    }
    if (m_tree->GetSelection() == item) {
        // No selection event: show it here.
        if (auto* data = dynamic_cast<FolderData*>(m_tree->GetItemData(item)); data != nullptr)
            show_folder(data->path);
    } else
        m_tree->SelectItem(item);
    m_tree->EnsureVisible(item);
}

void ModelLibraryPane::show_folder(const fs::path& folder)
{
    m_view   = View::Folder;
    m_folder = folder;
    wxGetApp().app_config->set(CONFIG_SECTION, "folder", m_folder.string());
    m_title->SetLabel(from_path(m_folder.filename().empty() ? m_folder : m_folder.filename()));
    std::vector<fs::path> files = list_directory(folder, false);
    const size_t          count = files.size();
    show_files(std::move(files), count == 0 ? _L("No models in this folder.") :
                                              wxString::Format(_L_PLURAL("%d model", "%d models", int(count)), int(count)));
}

void ModelLibraryPane::run_search()
{
    m_search_timer.Stop();
    m_view = View::Folder;
    const wxString query = m_search->GetValue().Strip(wxString::both).Lower();
    if (query.IsEmpty()) {
        if (!m_folder.empty())
            show_folder(m_folder);
        return;
    }
    if (m_root.empty())
        return;

    std::vector<fs::path>     found;
    size_t                    visited = 0;
    bool                      cut     = false;
    boost::system::error_code ec;
    for (fs::recursive_directory_iterator it(m_root, ec), end; !ec && it != end; it.increment(ec)) {
        if (++visited > MAX_SEARCH_ENTRIES || found.size() >= MAX_SEARCH_RESULTS) {
            cut = true;
            break;
        }
        const fs::path& path = it->path();
        if (is_hidden(path)) {
            if (directory_exists(path))
                it.disable_recursion_pending();
            continue;
        }
        if (file_exists(path) && is_model_file(path) && from_path(path.filename()).Lower().Contains(query))
            found.push_back(path);
    }
    sort_by_name(found);
    // TRN %s is what the person typed in the search box.
    m_title->SetLabel(wxString::Format(_L("Models named \"%s\""), m_search->GetValue().Strip(wxString::both)));
    const int count  = int(found.size());
    wxString  status = count == 0 ? _L("No models match the search.") :
                                    wxString::Format(_L_PLURAL("%d match", "%d matches", count), count);
    if (cut)
        // TRN %s is the count of matches, as in "500 matches".
        status = wxString::Format(_L("%s (the search stopped early: type more of the name)"), status);
    show_files(std::move(found), status);
}

void ModelLibraryPane::show_files(std::vector<fs::path> files, const wxString& status)
{
    uint64_t generation;
    {
        std::lock_guard<std::mutex> lock(m_queue->mutex);
        generation = ++m_queue->generation;
        m_queue->jobs.clear();
    }

    m_files = std::move(files);
    m_list->Freeze();
    m_list->DeleteAllItems();
    bool queued = false;
    for (size_t i = 0; i < m_files.size(); ++i) {
        const fs::path& path  = m_files[i];
        const auto      it    = m_thumb_index.find(path.string());
        const int       image = it != m_thumb_index.end() ? it->second : placeholder(lower_extension(path));
        m_list->InsertItem(long(i), item_label(path), image);
        if (it == m_thumb_index.end()) {
            std::lock_guard<std::mutex> lock(m_queue->mutex);
            m_queue->jobs.push_back({path, generation});
            queued = true;
        }
    }
    m_list->Thaw();
    if (queued)
        m_queue->cv.notify_all();
    // The new generation dropped the strip's waiting thumbnails.
    queue_thumbnails(m_recent_files);

    m_base_status = status;
    m_status->SetLabel(status);
    m_status->SetToolTip(status);
    update_buttons();
}

void ModelLibraryPane::queue_thumbnails(const std::vector<fs::path>& files)
{
    bool queued = false;
    {
        std::lock_guard<std::mutex> lock(m_queue->mutex);
        for (const fs::path& file : files)
            if (m_thumb_index.count(file.string()) == 0) {
                m_queue->jobs.push_back({file, m_queue->generation});
                queued = true;
            }
    }
    if (queued)
        m_queue->cv.notify_all();
}

wxString ModelLibraryPane::item_label(const fs::path& file) const
{
    wxString marks;
    if (NovaSliceHistory::is_favorite(file))
        marks += wxString::FromUTF8("\xE2\x98\x85");
    if (!NovaSliceHistory::printed_on(file).empty())
        marks += wxString::FromUTF8("\xE2\x9C\x93");
    return marks.IsEmpty() ? from_path(file.filename()) : marks + " " + from_path(file.filename());
}

void ModelLibraryPane::show_collection(bool favorites)
{
    if (!m_search->GetValue().IsEmpty())
        m_search->ChangeValue(wxEmptyString);
    // Clicking the folder that was on screen shows it again.
    m_tree->UnselectAll();
    m_view = favorites ? View::Favorites : View::Printed;
    std::vector<fs::path> files = favorites ? NovaSliceHistory::favorites() : NovaSliceHistory::printed();
    m_title->SetLabel(favorites ? _L("Favorites") : _L("Printed"));
    const size_t count = files.size();
    show_files(std::move(files),
               count > 0 ? wxString::Format(_L_PLURAL("%d model", "%d models", int(count)), int(count)) :
               favorites ? _L("No favorites yet. Right-click a model and choose Add to Favorites.") :
                           _L("Nothing printed yet. Models are marked when their project is printed, or from their right-click menu."));
}

void ModelLibraryPane::marks_changed()
{
    if (m_view == View::Favorites || m_view == View::Printed)
        show_collection(m_view == View::Favorites);
    else
        for (size_t i = 0; i < m_files.size(); ++i)
            m_list->SetItemText(long(i), item_label(m_files[i]));
    update_buttons();
    refresh_recent();
}

void ModelLibraryPane::refresh_recent()
{
    m_recent_files = NovaSliceHistory::recent_projects(10);
    m_recent->Freeze();
    m_recent->DeleteAllItems();
    for (size_t i = 0; i < m_recent_files.size(); ++i) {
        const fs::path& file  = m_recent_files[i];
        const auto      it    = m_thumb_index.find(file.string());
        const int       image = it != m_thumb_index.end() ? it->second : placeholder(lower_extension(file));
        // A copy kept in Project History carries the time it was kept; the strip shows the project's name alone.
        wxString name = from_path(file.stem());
        m_recent->InsertItem(long(i), name, image);
    }
    m_recent->Thaw();
    const bool any = !m_recent_files.empty();
    m_recent_title->Show(any);
    m_recent->Show(any);
    queue_thumbnails(m_recent_files);
    Layout();
}

void ModelLibraryPane::open_recent(const fs::path& project)
{
    const wxString file = from_path(project);
    CallAfter([this, file]() {
        // Unselected, so the same project can be clicked again.
        for (long row = m_recent->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED); row != -1;
             row      = m_recent->GetNextItem(row, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED))
            m_recent->SetItemState(row, 0, wxLIST_STATE_SELECTED);
        if (!wxGetApp().can_load_project())
            return;
        if (MainFrame* frame = wxGetApp().mainframe; frame != nullptr)
            frame->select_tab(wxString(TAB_ID_PREPARE));
        wxGetApp().plater()->load_project(file);
    });
}

void ModelLibraryPane::thumbnail_ready(const ThumbnailJob& job, const Thumbnail& thumb)
{
    if (!thumb.ok() || thumb.size != m_thumb_size)
        return;
    const std::string key = job.path.string();
    if (m_thumb_index.count(key) != 0)
        return;
    wxImageList* images = m_list->GetImageList(wxIMAGE_LIST_NORMAL);
    if (images == nullptr)
        return;
    if (images->GetImageCount() >= MAX_CACHED_THUMBNAILS) {
        // The items still showing a dropped thumbnail are given their placeholder again.
        reset_images();
        for (size_t i = 0; i < m_files.size(); ++i)
            m_list->SetItemImage(long(i), placeholder(lower_extension(m_files[i])));
        for (size_t i = 0; i < m_recent_files.size(); ++i)
            m_recent->SetItemImage(long(i), placeholder(lower_extension(m_recent_files[i])));
        images = m_list->GetImageList(wxIMAGE_LIST_NORMAL);
    }
    const int index    = images->Add(wxBitmap(image_from_thumbnail(thumb)));
    m_thumb_index[key] = index;
    for (size_t i = 0; i < m_files.size(); ++i)
        if (m_files[i] == job.path)
            m_list->SetItemImage(long(i), index);
    for (size_t i = 0; i < m_recent_files.size(); ++i)
        if (m_recent_files[i] == job.path)
            m_recent->SetItemImage(long(i), index);
}

void ModelLibraryPane::reset_images()
{
    m_list->AssignImageList(new wxImageList(m_thumb_size, m_thumb_size, true), wxIMAGE_LIST_NORMAL);
    // The strip shares the grid's images; the grid owns them.
    if (m_recent != nullptr)
        m_recent->SetImageList(m_list->GetImageList(wxIMAGE_LIST_NORMAL), wxIMAGE_LIST_NORMAL);
    m_thumb_index.clear();
    m_placeholder_index.clear();
}

// A tile with the file type written on it, until the thumbnail comes, or for good when the file has none.
int ModelLibraryPane::placeholder(const std::string& ext)
{
    if (const auto it = m_placeholder_index.find(ext); it != m_placeholder_index.end())
        return it->second;

    const int size = m_thumb_size;
    wxBitmap  bitmap(size, size);
    {
        wxMemoryDC     dc(bitmap);
        const wxColour back = m_list->GetBackgroundColour();
        const bool     dark = back.GetLuminance() < 0.5;
        dc.SetBackground(wxBrush(back));
        dc.Clear();
        const wxColour tile = dark ? back.ChangeLightness(130) : back.ChangeLightness(90);
        dc.SetBrush(wxBrush(tile));
        dc.SetPen(wxPen(tile));
        const int inset = size / 8;
        dc.DrawRoundedRectangle(inset, inset, size - 2 * inset, size - 2 * inset, size / 12.);
        wxFont font = m_list->GetFont();
        font.SetPointSize(std::max(7, font.GetPointSize() + 2));
        font.MakeBold();
        dc.SetFont(font);
        dc.SetTextForeground(dark ? wxColour(200, 200, 200) : wxColour(110, 110, 110));
        const wxString label = wxString::FromUTF8(ext.empty() ? std::string("?") : ext.substr(1)).Upper();
        const wxSize   text  = dc.GetTextExtent(label);
        dc.DrawText(label, (size - text.GetWidth()) / 2, (size - text.GetHeight()) / 2);
        dc.SelectObject(wxNullBitmap);
    }
    const int index           = m_list->GetImageList(wxIMAGE_LIST_NORMAL)->Add(bitmap);
    m_placeholder_index[ext] = index;
    return index;
}

std::vector<fs::path> ModelLibraryPane::selected_files() const
{
    std::vector<fs::path> out;
    for (long item = m_list->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED); item != -1;
         item      = m_list->GetNextItem(item, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED))
        if (item >= 0 && size_t(item) < m_files.size())
            out.push_back(m_files[size_t(item)]);
    return out;
}

// As a drop of the files from the file manager does: on Prepare's 3D view, and a project 3MF asks how to open it.
void ModelLibraryPane::add_to_plate(const std::vector<fs::path>& files)
{
    if (files.empty())
        return;
    wxArrayString names;
    for (const fs::path& file : files)
        names.Add(from_path(file));
    // Out of the list's event, which the loading would otherwise run inside.
    CallAfter([names] {
        MainFrame* frame  = wxGetApp().mainframe;
        Plater*    plater = wxGetApp().plater();
        if (frame == nullptr || plater == nullptr)
            return;
        frame->select_tab(wxString(TAB_ID_PREPARE));
        plater->select_view_3D("3D");
        plater->load_files(names);
    });
}

void ModelLibraryPane::update_buttons()
{
    m_add_btn->Enable(m_list->GetSelectedItemCount() > 0);
    // One model selected: its name, with when it was printed.
    wxString                    status   = m_base_status;
    const std::vector<fs::path> selected = selected_files();
    if (selected.size() == 1) {
        status                    = from_path(selected.front().filename());
        const std::string printed = NovaSliceHistory::printed_on(selected.front());
        if (!printed.empty())
            // TRN %s is the date and time a model was last printed.
            status += " - " + wxString::Format(_L("printed %s"), from_u8(printed));
    }
    m_status->SetLabel(status);
    m_status->SetToolTip(status);
}

void ModelLibraryPane::show_context_menu()
{
    const std::vector<fs::path> files = selected_files();
    if (files.empty())
        return;
    wxMenu menu;
    const int add_id      = wxWindow::NewControlId();
    const int folder_id   = wxWindow::NewControlId();
    const int copy_id     = wxWindow::NewControlId();
    const int favorite_id = wxWindow::NewControlId();
    const int printed_id  = wxWindow::NewControlId();
    const bool all_favorite = std::all_of(files.begin(), files.end(), [](const fs::path& f) { return NovaSliceHistory::is_favorite(f); });
    const bool all_printed  = std::all_of(files.begin(), files.end(), [](const fs::path& f) { return !NovaSliceHistory::printed_on(f).empty(); });
    menu.Append(add_id, _L("Add to Plate"));
    menu.AppendSeparator();
    menu.Append(favorite_id, all_favorite ? _L("Remove from Favorites") : _L("Add to Favorites"));
    menu.Append(printed_id, all_printed ? _L("Clear Printed Mark") : _L("Mark as Printed"));
    menu.Bind(wxEVT_MENU, [files, all_favorite](wxCommandEvent&) {
        for (const fs::path& file : files)
            NovaSliceHistory::set_favorite(file, !all_favorite);
    }, favorite_id);
    menu.Bind(wxEVT_MENU, [files, all_printed](wxCommandEvent&) {
        for (const fs::path& file : files)
            NovaSliceHistory::set_printed(file, !all_printed);
    }, printed_id);
    menu.AppendSeparator();
    menu.Append(folder_id, _L("Show in Folder"));
    menu.Append(copy_id, _L("Copy Path"));
    menu.Enable(folder_id, files.size() == 1);
    menu.Bind(wxEVT_MENU, [this, files](wxCommandEvent&) { add_to_plate(files); }, add_id);
    menu.Bind(wxEVT_MENU, [files](wxCommandEvent&) { desktop_open_any_folder(files.front().string()); }, folder_id);
    menu.Bind(wxEVT_MENU, [files](wxCommandEvent&) {
        wxString text;
        for (const fs::path& file : files)
            text += (text.IsEmpty() ? "" : "\n") + from_path(file);
        if (wxTheClipboard->Open()) {
            wxTheClipboard->SetData(new wxTextDataObject(text));
            wxTheClipboard->Close();
        }
    }, copy_id);
    m_list->PopupMenu(&menu);
    wxWindow::UnreserveControlId(add_id);
    wxWindow::UnreserveControlId(folder_id);
    wxWindow::UnreserveControlId(copy_id);
    wxWindow::UnreserveControlId(favorite_id);
    wxWindow::UnreserveControlId(printed_id);
}

// The Plater takes the drop as it takes files from the file manager.
void ModelLibraryPane::begin_drag()
{
    const std::vector<fs::path> files = selected_files();
    if (files.empty())
        return;
    wxFileDataObject data;
    for (const fs::path& file : files)
        data.AddFile(from_path(file));
    wxDropSource source(data, m_list);
    source.DoDragDrop(wxDrag_CopyOnly);
}

// ---- the controller --------------------------------------------------------------------------------------------

ModelLibrary& ModelLibrary::instance()
{
    static ModelLibrary library;
    return library;
}

wxWindow* ModelLibrary::create_page(wxWindow* parent)
{
    m_pane = new ModelLibraryPane(parent);
    return m_pane;
}

void ModelLibrary::toggle()
{
    MainFrame* frame = wxGetApp().mainframe;
    if (frame == nullptr || frame->m_tabpanel == nullptr)
        return;
    if (on_screen()) {
        // Back where the person came from, else to Prepare.
        const wxString back = m_previous_tab.IsEmpty() || m_previous_tab == TAB_ID_LIBRARY ? wxString(TAB_ID_PREPARE) : m_previous_tab;
        frame->select_tab(back);
    } else
        show();
}

void ModelLibrary::show()
{
    MainFrame* frame = wxGetApp().mainframe;
    if (frame == nullptr || frame->m_tabpanel == nullptr || m_pane == nullptr)
        return;
    const wxString current = frame->m_tabpanel->GetSelectedPageName();
    if (current != TAB_ID_LIBRARY)
        m_previous_tab = current;
    frame->select_tab(wxString(TAB_ID_LIBRARY));
}

bool ModelLibrary::on_screen() const { return m_pane != nullptr && m_pane->IsShownOnScreen(); }

bool ModelLibrary::owns_focus(const wxWindow* focus) const
{
    return m_pane != nullptr && focus != nullptr && (focus == m_pane || m_pane->IsDescendant(const_cast<wxWindow*>(focus)));
}

fs::path ModelLibrary::library_root()
{
    AppConfig* config = wxGetApp().app_config;
    if (config == nullptr)
        return {};
    const fs::path root = fs::path(config->get(CONFIG_SECTION, "root"));
    return !root.empty() && directory_exists(root) ? root : fs::path();
}

bool ModelLibrary::save_downloads()
{
    AppConfig* config = wxGetApp().app_config;
    return config == nullptr || config->get(CONFIG_SECTION, "save_downloads") != "0";
}

void ModelLibrary::set_save_downloads(bool save)
{
    if (AppConfig* config = wxGetApp().app_config; config != nullptr)
        config->set(CONFIG_SECTION, "save_downloads", save);
}

fs::path ModelLibrary::download_folder()
{
    const fs::path root = library_root();
    if (root.empty() || !save_downloads())
        return {};
    const fs::path folder = root / "MakerWorld";
    boost::system::error_code ec;
    fs::create_directories(folder, ec);
    if (ec || !directory_exists(folder)) {
        BOOST_LOG_TRIVIAL(warning) << "Model Library: cannot make " << folder.string() << ": " << ec.message();
        return {};
    }
    return folder;
}

void ModelLibrary::file_added(const fs::path& path)
{
    if (m_pane != nullptr)
        m_pane->refresh_if_showing(path.parent_path());
}

void ModelLibrary::pane_destroyed(ModelLibraryPane* pane)
{
    if (m_pane == pane)
        m_pane = nullptr;
}

}} // namespace Slic3r::GUI
