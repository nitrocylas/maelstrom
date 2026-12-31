# Fleet

Maelstrom stays connected to every printer in the house at once, whatever brand it is, and can send one
project to several of them in one go. Stock Orca has one live printer: the one whose preset is selected.

## Parts

- `src/slic3r/Fleet/`: everything without UI. No wx widgets and no `wxGetApp()`, so it can be unit tested.
  - `PrinterLink`: one connection to one printer. One implementation per brand.
  - `FleetService`: owns the links, one worker thread each, and the latest status. Outlives the page.
  - `FleetStore`: the saved printer list. `FilamentMatcher`: project filaments to loaded slots. A filament stays without
    a slot when nothing loaded comes close. `ColorMemory` keeps the pairs he agreed to, they win the next time.
  - `SpaghettiWatch`: one camera picture per printing printer every 10 s (`StillCamera`), judged on this PC by
    `SpaghettiDetector` (Obico's model on ONNX Runtime, `resources/spaghetti`). `SpaghettiJudge` wants several bad
    pictures in a row. `PrintWatch` looks at the status instead: heaters that go cold and the like.
  - `FleetSlicer`: slices for one printer in a child process.
- `src/slic3r/GUI/FleetPanel`: the Fleet tab, a web view on `resources/web/fleet`.
- `src/slic3r/GUI/FleetJobs`: prepares presets on the UI thread, then slice, match, review, send.
  `FleetPairing` is the part of it that keeps the user's own pairings when spools change.
  `FleetPlateCheck` says which printers could take a plate, before anything is sliced.
  `FleetQueue` keeps reviewed jobs until their printer is free, in `<data_dir>/fleet`: `queue.json` with the
  sliced files next to it. It survives a restart and never starts anything.
- `src/slic3r/GUI/PrintGuard`: what happens when the watch sees strands: a notification, a card on the pages, and a
  pause only if he switched that on. It never cancels.
- `src/slic3r/GUI/PrintHistory`: which project was printed where, `<data_dir>/fleet/history.json`. Shown on the
  Project tab (`GUI/Project`, `resources/web/project`).
- `src/slic3r/GUI/FleetNotifier`: the Windows notifications. `FleetAlerts` decides what is worth one.
- `src/slic3r/GUI/ModelsPanel`: the Models tab (MakerWorld, Creality Cloud, Printables, Thingiverse).

## Rules

- **G-code is per printer.** A job is always sliced again with the target printer's own presets. Never send
  one printer's G-code to another.
- **Nothing starts by surprise.** Sending shows the filament pairing first and starts only on the user's
  click. A printer that is busy, errored or in an unknown state is never started, and gets no file while it prints.
- **The queue waits for him.** Only "Bed is clear, start" starts a queued job, one job per click. The printer's
  state and the loaded spools are checked again right before the start. If the pairing isn't the one he queued,
  the job becomes a review first. It leaves the queue, and its file is deleted, once the printer has taken it. A
  cancelled or failed start leaves it there. At most 10 jobs per printer.
- **Sent is not started.** A send succeeds when the printer is seen taking the job.
- **A control is for the print he sees.** Pause, resume and cancel share one thread with uploads. They are
  refused while a file is being sent, and dropped when they waited too long or another print runs by then.
- **A cancel can be too late.** If the start already went out the job ends as failed, with a warning that the
  printer may still begin.
- **Pausing is done when the printer says so.** The K2 answers a pause, resume or cancel before it does it. The app
  asks it for up to 12 s, and says so when it hasn't confirmed.
- **An old error doesn't hide a new one.** A K2 can print on with an error nobody cleared and then stay silent about
  the next jam. He is told once after 90 s, and a K2 that shows an error takes no job until it is cleared there.
- **A changed plate is noticed.** `PlateFingerprint` notes the parts, their places and the settings when a job is
  sliced. A review of an older version says so, and the page asks before it is sent. Queued jobs stay as they are.
- **A colour goes to the head he wants.** On the H2C, picking a spool of the other head only works after slicing again.
  That pick is kept for the printer until the job goes out, never for the heads he set himself in Prepare.
- **A part its nozzle can't reach is named.** The H2C's right nozzle doesn't get to the left 25 mm of the bed. When a
  part is there and its spool feeds that nozzle, the slice stops and says which part to move, which way and how far.
- **Memory.** Cameras run only while their view is visible. Hidden web views are destroyed. Nothing keeps
  a growing history. Frames replace each other, they don't queue. A second slice only starts next to the
  first when enough memory is free, otherwise it waits for its turn.
- **Print goes to Fleet.** The Print button opens the send dialog unless the printer preset has its own host
  address. The open print profile counts. `process_preset` is only kept for old printer lists.
- **A speed stays.** `SpeedHold` sends the speed he picked again when the file sets it back to 100 % at a colour
  change, until the print ends. Any other value is his own doing at the printer and ends it. Only while the app runs.
- **The layer comes from the file.** The Creator divides the height by that of the first layer, the K2 counts Z hop
  as layers. `LayerMap` knows where each layer starts in the G-code, `layer_fix()` looks up how far the printer is in
  it and puts the right layer into the status before anybody sees it. Only for prints sent from here.
- **The tower is checked in the G-code.** `TowerCheck` follows the nozzle over the prime tower of every slice and counts
  slow rubbing, long ways without a lift and spots that get more plastic than fits. It is one of the `checks`, red when
  it happens about once every 20 layers or more.
- **A change has to show.** Heat, speed and fans count as set once the printer reports them. Limits are checked
  against a fresh status, and a nozzle that is printing can't be set too cold to print.
- **Estimates are hints.** What is left on a spool is worked out from a percentage of 1 kg. It warns, it never
  stops a job.
- **Secrets.** Access codes stay in C++. The page only learns whether one is saved.

## Page protocol

The page uses `window.orca.postMessage(obj)` and `window.orca.onMessage(cb)`, where the callback gets
`{data: obj}`. Every message has a `type`.

Page to app:

| type | fields |
|---|---|
| `ready` | |
| `printer.add` / `printer.update` | `printer: {id?, name, kind, host, serial, access_code, host_type, printer_preset, process_preset, clear_code?}`. An empty `access_code` keeps the saved one, `clear_code` drops it |
| `printer.remove` | `id` |
| `printer.control` | `id, action: pause/resume/cancel` |
| `printer.light` | `id, value` |
| `printer.plate_clear` | `id` (only offered while `status.plate_waiting` is set) |
| `printer.adjust` | `id, key, index, value` (one of the status' `settings`, answered with `adjusted`) |
| `notify.set` | `value` (Windows notifications on or off) |
| `phone.get` / `phone.set` / `phone.code` / `phone.forget` | nothing, `value`, `value`, `phone` (see phone.md, answered with `phone`) |
| `discover` | |
| `camera.open` | `id` |
| `camera.offer` | `id, sdp` |
| `camera.close` | `id` |
| `camera.still` | `id, jpeg` (base64), every 8 s from an open mjpeg camera when `camera.ready` asked to share |
| `job.check` | `plate` (which printers could take it, answered with `check`) |
| `job.prepare` | `printers: [id], plate` |
| `job.assign` | `printer, filament, unit, index` (the user changed a pairing) |
| `job.send` | `printers: [id], start, level_bed` |
| `job.cancel` | `printer` |
| `queue.add` | `printers: [id], level_bed, copies: {id: count}` (jobs in review, once each without `copies`) |
| `queue.start` | `printer, job` (the first one, by the id he saw. Answered with a `job` or an `error`) |
| `queue.move` | `printer, job, to` (the place from 0) |
| `queue.remove` | `printer, job` |
| `watch.set` | `id, enabled, sensitivity: low/normal/high, pause` |
| `watch.ignore` | `id` (he says the print is fine) |
| `watch.picture` | `id` (answered with a `watch.picture`) |

App to page:

| type | fields |
|---|---|
| `state` | `printers: [{record, status, camera, queue}], presets: [{name, vendor}], host_types: [], project: {name, plates, filaments}, notify, copies` (`copies` says this app knows them) |
| `status` | `id, status, camera, watch: {possible, enabled, sensitivity, pause, state: waiting/watching/no_picture, alert: {key, level, paused}}` |
| `watch.picture` | `id, key, jpeg, strands: [[left, top, right, bottom]]` (0 to 1) |
| `project` | `project` |
| `visible` | `value` (false while the tab or the window is hidden; WebView2 doesn't tell the page) |
| `send.open` | `plate, preset` (the Print button in Prepare) |
| `adjusted` | `id, key, index, error` (empty once the printer reports the new value) |
| `discover.found` | `printer` |
| `discover.done` | `error` |
| `camera.ready` | `id, kind: none/mjpeg/webrtc/frames, url, share` |
| `camera.answer` | `id, sdp, error` |
| `camera.frame` | `id, jpeg` (base64) |
| `check` | `plate, filaments, printers: [{printer, verdict, missing: [filament]}]` |
| `queue` | `printer, jobs: [{id, title, seconds, grams, problem}]` (the next one first) |
| `job` | `printer, stage, progress, error, title, queued, start, plate, seconds, grams, waste_grams, filament_changes, assignments: [{filament, slot, left}], unmatched: [filament], uncertain, loose: [filament index], low: [{filament, left, needed}], checks: [{key, ok, title, text}], look: {full}` |
| `phone` | `on, busy, address, error, code, phones: [{id, name, paired}]` |
| `error` | `message` |

`kind` is `creality/flashforge/bambu/moonraker/send_only`. Printer `state` is
`offline/needs_auth/idle/preparing/printing/paused/finished/error/busy`.
Job `stage` is `waiting/slicing/review/uploading/starting/done/failed/cancelled/queued`.
`verdict` is `ready/close/missing/unknown/too_big`. Printers that can't be reached are left out of a `check`, and
`filaments` in it is how many the plate uses, 0 when there is nothing to print.
`waste_grams` is the purge and the prime tower and part of `grams`. It and `filament_changes` are -1 when not known.
`loose` are the pairs whose colours are only close.
`look` is a picture of the plate in the colours of the chosen slots, null until it is drawn and while a new one is made.
The K2 also purges by itself at every colour change, which no figure here includes. `left` and `needed` are grams.
`status.light` is null when the printer has no light that can be switched.
`status.plate_waiting` is true while the printer takes no job until its plate was confirmed clear (Flashforge, after every
print). Only a click confirms it, the app can't see whether the bed is empty.
`queued` in a `job` is its id in the queue, empty for one that was just sliced. The stage `queued` means it was
put in the queue and is no job any more. `problem` says why a queued job can't start, empty when it can. `queue`
in `state` is the same list as `jobs` in a `queue` message.
`start` is true once the job was sent to be printed and not just stored. A `job` for a printer that has none,
the answer to a `job.prepare` or `job.cancel` that came to nothing, only has `printer, stage, error`.
`discover` during a running search repeats what that search has found so far.
`project` is null when the plate is empty. JSON field names are the C++ member names.

## Workshop page

Same transport, its own messages. The shelf, the print history and the prices are files in the data folder.
A spool keeps its `spot` (row letter and number, "B7") while it is in a printer (`printer, unit, index`).

Page to app:

| type | fields |
|---|---|
| `ready` | |
| `spool.put` | `spool: {id, brand, material, name, color, full_grams, left_grams, reel_grams, price, opened, spot, printer, unit, index}`. An empty `id` adds one. Answered with `spool.saved` or `error` |
| `spool.remove` | `id` |
| `spool.find` | `color, material` (answered with `found`) |
| `shelf.resize` | `rows, columns` |
| `run.show` | `id` (answered with `run`) |
| `run.judge` | `id, bad, remark` |
| `run.open` | `id` |
| `cost.set` | `key, value`, or `project, value` for the price of a project |
| `nozzle.set` / `nozzle.even` | `key, nozzle`, and `value` for `set`. `even` gives all nozzles the value of that one |
| `nozzle.save` | |

App to page:

| type | fields |
|---|---|
| `state` | `rows, columns, spools, printers: [{id, name, slots}], runs, project, nozzles, costs`. `project` and `nozzles` can be null |
| `found` | `color, material, advice: {how: same/shade/none, spools: [{spool, how}], buy: [{line, name, code, color}]}` |
| `run` | `id, noted, other, differences: [{label, this, other}]` (compared with the last one that went the other way) |
| `spool.saved` | |
| `error` | `message` |

`buy` only has products from Bambu's own colour list that ships with the app. It is empty for a material that isn't in there.

## 3D view on Device

`PlateModel` saves what is on a plate as `model.js` next to its pictures: every part with its colour, at most
300,000 triangles, as a script because the page can't read other files from `file://`. `picture.model` is its
address, empty when there is none (a plate with more than 1.5 million triangles, or a set from an older version).
`device/js/spin.js` loads it when he opens the 3D tab and drops it when he leaves the tab, the printer or the page,
`home/js/live_model.js` draws it. Printed layers are solid, the rest is thin lines. It knows the layer, not where
the nozzle is.
