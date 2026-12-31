# Memory of a sliced plate

A two day multicolour plate has about eleven million moves. What is kept of them decides how much RAM
Maelstrom takes, far more than the project or the settings do.

- **The slicer's list** (`GCodeProcessorResult::moves`, 96 bytes a move). Once the preview has read it, only the
  statistics export and showing the plate again need it, so `pack_moves()` squeezes it without loss
  (`GCode/PackedMoves`, blosc with LZ4). Plates that are sliced but not shown are packed in
  `Plater::priv::pack_finished_plate()`. Ask `has_moves()` whether a plate has any; `moves` alone is empty when packed.
  Packing and unpacking need the result's lock.
- **The preview's vertices** (`libvgcode::PathVertex`, 56 bytes). Fan speed, temperature, pressure advance,
  acceleration and jerk are the same for thousands of moves, so a vertex holds the number of a set in
  `MoveSettingsList`. Read them with `Viewer::get_move_settings()`.
- **The upload to the graphics card** builds one buffer after the other. Uploading in small pieces makes AMD's driver
  keep all of it in RAM a second time (measured: 380 MB more).
- **The slicer's allocator** keeps what it freed. `release_spare_memory()` hands it back after slicing and after
  switching projects.

## Measuring

`tools/measure_day.py` opens, slices and previews projects in turn in the hidden copy. `tools/resident.py <pid>` shows
what of a running program is in RAM. The graphics driver books most of a gigabyte that never gets there, so compare
the "in RAM" numbers, not the committed ones.
