# Project tabs

Several projects open at once, as tabs in the title bar. Only the one in front is loaded. The others
sleep on disk, so five tabs need about as much memory as one.

## Parts (`src/slic3r/GUI`)

- `ProjectTabs`: the row of tabs and its JSON. No wx, unit tested.
- `ProjectTabStore`: the files, in `<data_dir>/tabs`. Also unit tested.
- `ProjectTabLayout`: which pixel belongs to which tab. `ProjectTabBar` draws it and takes the clicks.
- `ProjectTabSwitcher`: the rules. It puts one project to sleep and wakes the other.
- `Plater::suspend_project` and `Plater::resume_project`: the actual saving and loading.

## What a sleeping tab keeps

`tabs/tab-<id>/project.3mf` holds the models, plates, presets and preset edits that aren't saved yet. The
G-code of sliced plates lies next to it, so a sliced project can be printed right after switching back.
`tabs.json` keeps the order, names, unsaved marks, current plate, and whether Preview was open.

Undo history is not kept. Undo starts fresh after a switch.

## Rules

- **Nothing is freed before it is stored.** If a project can't be written, it stays open and he is told.
- **No switch while slicing in Prepare.** Fleet jobs don't block one: they slice from their own copy.
- **Closing a tab asks about unsaved work, closing the app doesn't** while there is more than one tab. They all
  come back at the next start. With a single tab the app asks as OrcaSlicer always did.
- **After a crash** the recovered project takes the place of the tab that was open. The others still sleep.
  OrcaSlicer's backup only holds what changed and reads the other meshes from the file the project was loaded
  from. For a woken tab that is the tab's own `project.3mf`, so that link must stay. The project gets its real
  name back afterwards. If the backup can't be loaded, the tab's stored copy is opened instead.
- **His own file wins when it is newer.** Saving or opening a project marks the tab's stored copy as outdated. If the
  app then ends without closing properly, the tab comes back from his file. Closing or switching stores it anew.
- **A damaged or missing `tabs.json` costs no project.** It is kept as `tabs.json.damaged`, and every folder with a
  `project.3mf` comes back as "Recovered project N". Before, the folders were deleted as leftovers.
- **Closing the app while a project is being opened** is put off. When Windows shuts down and can't wait, the tabs on
  disk stay as they are.
- **One window owns the tabs.** A second one keeps its tabs in a temporary folder, gone when it closes.
  `single_instance` is on by default for that reason.
- A `.3mf` opened from Explorer gets its own tab, or the tab it is already open in is shown. When the
  open project can't be put away right now, nothing is opened: it would replace that project.
- **Saving never puts an old version over a new one.** His models get rebuilt by other programs while they are
  open. `ProjectFile` notes how the file looked when it was opened, and saving offers a copy if that changed.
  Opening a rebuilt file again loads it fresh, the old tab only stays if it has unsaved changes.
- **Several files opened together are a project without a file.** Saving asks for a name, it doesn't write all of
  them into the first one.

## Checking it

`tools/hidden_app.py` (next to the source tree) runs a copy of the app on a desktop of its own, with its own
settings and no printers. The 3D view never shows up in its screenshots.
