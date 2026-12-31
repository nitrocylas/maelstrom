# Connect a printer

Open the **Fleet** tab and press **Find my printers**, or **Add printer** when you already have one. The printer and the PC
have to be on the same network.

## 1. Find it

![Printers found on the network](images/setup-find.png)

Maelstrom looks for printers by itself. Press **Add** next to yours. If it isn't there, pick its brand under **Enter it by
hand**. Guest Wi-Fi and some firewalls block the search, typing the address in still works.

## 2. Get it ready

![What to switch on at the printer](images/setup-ready.png)

| Printer | On its own screen |
|---|---|
| Creality K2 | Nothing to switch on |
| Flashforge | Network settings: turn on **LAN-only mode** and keep the check code in sight |
| Bambu Lab | **Settings**, then **WLAN**: turn on **LAN Only** and **Developer Mode** and keep the access code in sight. Put in a USB stick or memory card if there is none |
| Klipper | Nothing. Have the address you open Mainsail or Fluidd with |

On a Bambu Lab, LAN Only switches off Bambu Handy and the cloud for that printer. You can turn it back at any time.

## 3. Its details

![Name, address, serial number and code](images/setup-details.png)

What the search found is already filled in. The **printer preset** decides how jobs for it are sliced. If your model isn't in
the list, open the printer list in **Prepare**, choose **Select/Remove printers** and tick it there.

## 4. Connect

![The printer is connected](images/setup-connected.png)

Maelstrom waits for the printer's first answer and shows the colours it has loaded. That's it. Open a model in Prepare and
press **Print**.

## When it doesn't work

**It doesn't answer.** Check that it is on and on the same network, and that the address still matches the one on its screen.
Routers hand out new addresses now and then. A fixed address in the router's settings stops that.

**It turned the code down.** Type it again. The Flashforge check code cares about capital letters, and a Bambu Lab can make a
new code when its network settings are changed.

**It connects, but won't print.** A Bambu Lab needs Developer Mode, and a USB stick or memory card in it. A Flashforge takes
nothing until the last print is off its plate: press **Plate is clear** on its card.

**The model isn't in the preset list.** See step 3.

The codes stay on your PC, in `%APPDATA%\Maelstrom\fleet.json`. Don't share that file.
