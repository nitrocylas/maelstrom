# Home page

Home shows one print bed per printer with what is on it, the projects opened last and the newest favourites.
It only looks. Starting, pausing and everything else that touches a printer stays in Fleet, where the
question whether the bed is clear is asked.

## Pictures

`PlatePicture` draws a plate in software, so it can run on a background thread and the 3D view keeps the
graphics card. It leaves the bed out: the page draws that itself from lines with the same camera
(`bed_lines`), in the colours of the theme.

A plate is drawn once at 32 heights (`PlatePictureSet::STAGES`), closer together near the bed because most of
what gets printed is flat. Showing progress is then just loading another file.

`<data_dir>/pictures` (`PlatePictureStore`):

| Folder | Holds | Made |
| --- | --- | --- |
| `printers/<printer id>` | the job a printer was started with | copied when the start was confirmed |
| `queue/<job id>` | a job that waits | copied when it was put in the queue, gone with the job |
| `projects/<hash of the path>` | the most colourful plate of a project in the list | drawn when it is opened or saved and changed since |

A picture is only shown when the name the printer reports is the one the job was sent with. A print started
somewhere else is looked up in the projects by its name. That picture is marked as a guess, and projects with
several plates are left out, because nobody knows which one it is. Without a match the bed stays empty.

## Messages

App to page, through `window.postMessage(object)`. `HomeFeed` sends these while Home is open and the window isn't minimized:

- `home_printers`: `printers[]` with `id`, `name`, `state`, `message`, `job`, `progress`, `seconds_left`,
  `last_print_failed`, `loaded`, `queue[]`, `bed` (lines) and `picture` (null or `now`, `full`, `bed`, `guess`).
- `home_projects`: `projects[]` with `path`, `name`, `time`, `missing`, `picture`, `thumbnail`.
- `home_favourites`: `favourites[]` with `title`, `site`, `thumb`, `link`.

Page to app: `home_ready` asks for all of the above, `home_open_model {link}` opens a favourite in Models. The
other commands are the ones the home page of OrcaSlicer already had.

`tools/check_home.py` next to the source folder runs the page in a hidden copy with pretend printers.
