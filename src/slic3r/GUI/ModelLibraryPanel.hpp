#pragma once

#include <boost/filesystem/path.hpp>

class wxWindow;

namespace Slic3r { namespace GUI {

class ModelLibraryPane;

// The Model Library: a dock pane (on the right of the 3D view by default; it can be moved or float) that browses a
// folder of models chosen by the person, with a folder tree, a thumbnail grid and a name search across the whole
// library. A model goes onto the plate by a double click, the Add button, or by dragging it onto the 3D view, the
// same way a file dropped from the file manager does. Thumbnails come from the image a 3MF carries, else from the
// mesh of an STL or OBJ drawn in a background thread, and are cached on disk under the data directory.
//
// One per app. The pane is a child of the Plater, so a main-window rebuild (a language change) destroys it; whether it
// was open and the folders it showed live in AppConfig ([model_library]), so restore() builds it again. UI thread.
class ModelLibrary
{
public:
    static ModelLibrary& instance();

    ModelLibrary(const ModelLibrary&)            = delete;
    ModelLibrary& operator=(const ModelLibrary&) = delete;

    // Hides the pane when it is on screen, else shows it, as View > Model Library and its shortcut do.
    void toggle();
    // Builds the pane on first use and shows it, selecting Prepare when the current tab is neither Prepare nor Preview.
    void show();
    // The pane's window is shown on screen.
    bool on_screen() const;
    // At startup and after a main-window rebuild: builds the pane again if it was open, without changing the tab.
    void restore();
    // `focus` is in the pane: Delete and the clipboard keys there must not edit the 3D scene.
    bool owns_focus(const wxWindow* focus) const;

    // The library's folder, or empty when none is chosen or it is gone.
    static boost::filesystem::path library_root();
    // Models opened from MakerWorld are saved in the library's MakerWorld folder. On by default.
    static bool save_downloads();
    static void set_save_downloads(bool save);
    // Where a model opened from MakerWorld is saved: the library's MakerWorld folder, made if missing, while saving
    // downloads there is on; else empty, for the download folder. UI thread.
    static boost::filesystem::path download_folder();
    // A model was saved at `path`: the pane shows it if it is showing that folder.
    void file_added(const boost::filesystem::path& path);

private:
    friend class ModelLibraryPane;
    ModelLibrary() = default;

    void build_pane();
    void set_wanted(bool wanted);
    void pane_destroyed(ModelLibraryPane* pane);

    ModelLibraryPane* m_pane = nullptr;
};

}} // namespace Slic3r::GUI
