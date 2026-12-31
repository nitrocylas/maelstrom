<div align="center">

<img alt="Maelstrom logo" src="resources/images/OrcaSlicer_192px.png" width="120" height="120">

# Maelstrom

One slicer for every printer you own, all of them on one page.

[Download](../../releases/latest) · [Connect a printer](docs/connect-a-printer.md) · [Build it](#build-it-yourself)

</div>

![The Fleet page with four printers](docs/images/fleet.png)

Maelstrom is a fork of [OrcaSlicer](https://github.com/OrcaSlicer/OrcaSlicer) 2.5.3 for people with more than one printer,
and more than one brand. Creality, Flashforge, Bambu Lab and Klipper printers sit next to each other, and one project can go
to any of them. It talks to them over your own network. No account, no cloud.

## What it adds

- **Fleet page.** Every printer with its camera, temperatures, spools and time left. Pause, resume, light, speed and fans from there.
- **Sliced for the printer it goes to.** Send one plate to a K2 and a P1S and each gets its own slice.
- **Colours matched to what is loaded.** You see which spool each colour lands on before anything starts, and can change it.
- **A queue that waits for you.** The next job starts when you say the bed is clear, never by itself.
- **It watches the print.** Looks for spaghetti through the camera, on your own PC, and sends a Windows notification.
- **Priming without a prime tower.** Colour changes can be primed into the tree supports.
- **Prime tower check.** Every slice is played through to see whether the nozzle rubs the tower.
- **Workshop.** Your spools, what was printed, and what it cost.
- **AI connection.** Any app that speaks MCP can look, slice and prepare a print. [It has to ask you before printing](docs/HLSD/ai-connections.md).
- Seven colour themes, project tabs, and a browser for the model sites.

Everything OrcaSlicer does is still there.

## Printers

| | See it live | Send and start | You need |
|---|---|---|---|
| Creality K2 with CFS | yes | yes | nothing |
| Flashforge Creator 5 / 5 Pro | yes | yes | LAN-only mode, check code, serial number |
| Bambu Lab | yes | yes | LAN Only, Developer Mode, access code, serial number |
| Klipper with Moonraker | yes | yes | its address |
| OctoPrint, PrusaLink, Duet and others | no | send only | its address |

Used every day with a Creality K2, a Flashforge Creator 5 Pro and a Bambu Lab H2C. Klipper and other models may
work, but have had little or no testing.

## Get started

1. Download `Maelstrom_Windows_x64.zip` from the [latest release](../../releases/latest).
2. Right-click it, **Extract All**, and open the `Maelstrom` folder.
3. Start `maelstrom.exe`. Windows may say it doesn't know the app, because it isn't signed: **More info**, then **Run anyway**.
4. Pick your printer models in the setup window.
5. Open the **Fleet** tab and press **Find my printers**. It takes you through the rest. Stuck? [Connect a printer](docs/connect-a-printer.md).

Windows 10 or 11, 64 bit. If pages stay empty, install Microsoft's [WebView2](https://go.microsoft.com/fwlink/p/?LinkId=2124703).
Mac and Linux builds have not been tried.

Settings are kept in `%APPDATA%\Maelstrom`, apart from OrcaSlicer's. The access codes of your printers are in there too,
in `fleet.json`, so don't share that file.

## Build it yourself

Visual Studio 2022 with C++, CMake, Git and Strawberry Perl. Then:

```bat
build_win.bat -d -s
```

`-d` builds the dependencies and is only needed the first time. `build_win.bat -h` lists the other options, `--run-tests`
runs the tests. The app ends up in `build\src\Release`.

New here? [docs/HLSD/fleet.md](docs/HLSD/fleet.md) explains how the Fleet part is put together.

## Licence and thanks

[GNU Affero General Public License, version 3](LICENSE.txt), like OrcaSlicer.

Maelstrom stands on [OrcaSlicer](https://github.com/OrcaSlicer/OrcaSlicer) by SoftFever and its community, which came from
[Bambu Studio](https://github.com/bambulab/BambuStudio), [PrusaSlicer](https://github.com/prusa3d/PrusaSlicer) and
[Slic3r](https://github.com/Slic3r/Slic3r). The spaghetti detection uses the model of [Obico](https://github.com/TheSpaghettiDetective/obico-server)
on Microsoft's [ONNX Runtime](https://github.com/microsoft/onnxruntime). The pressure advance pattern test comes from Andrew
Ellis' generator, and Sineos' before it.

Maelstrom is its own project. It isn't made or supported by OrcaSlicer or any printer maker, so please report problems here
and not to them.
