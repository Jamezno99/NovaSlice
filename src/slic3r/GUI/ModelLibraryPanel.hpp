#pragma once

#include <boost/filesystem/path.hpp>
#include <wx/string.h>

class wxWindow;

namespace Slic3r { namespace GUI {

class ModelLibraryPane;

// The Model Library: the main window's Library tab, which browses a folder of models chosen by the person, with a
// folder tree, a grid of large thumbnails and a name search across the whole library. A double click or Add to Plate
// puts a model on the current plate in Prepare, the way a file dropped from the file manager does. Thumbnails come
// from the image a 3MF carries, else from the mesh of an STL or OBJ drawn in a background thread, and are cached on
// disk under the data directory.
//
// One per app. The page belongs to the main window's tab bar, so a main-window rebuild (a language change) makes a new
// one; the folders it showed live in AppConfig ([model_library]). UI thread.
class ModelLibrary
{
public:
    static ModelLibrary& instance();

    ModelLibrary(const ModelLibrary&)            = delete;
    ModelLibrary& operator=(const ModelLibrary&) = delete;

    // The Library tab's page, for the main window to add to its tab bar.
    wxWindow* create_page(wxWindow* parent);
    // Goes to the Library tab; from it, back to the tab shown before. View > Model Library and Ctrl+L.
    void toggle();
    // Goes to the Library tab.
    void show();
    // The Library tab is the one shown.
    bool on_screen() const;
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

    void pane_destroyed(ModelLibraryPane* pane);

    ModelLibraryPane* m_pane = nullptr;
    // The tab to go back to.
    wxString          m_previous_tab;
};

}} // namespace Slic3r::GUI
