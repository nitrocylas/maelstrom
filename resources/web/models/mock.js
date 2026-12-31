// Stands in for the app when index.html?mock is opened in a normal browser. Never loaded inside the app.
(function () {
  const sites = [
    { id: "makerworld", name: "MakerWorld" },
    { id: "creality", name: "Creality Cloud" },
    { id: "printables", name: "Printables" },
    { id: "thingiverse", name: "Thingiverse" },
  ];
  const titles = [
    "Articulated gecko", "Filament swatch box with lid", "Stackable spool rack for the K2 Plus",
    "Desk cable comb", "Planetary gear fidget", "Wall hook that holds a drill, a driver and the bit box you keep losing",
    "Hexagon drawer system", "Low poly fox", "Camera mount for the Creator 5 Pro", "Tiny greenhouse",
    "Controller stand", "Bag clip", "\u{1F98E} Flexi axolotl", "<b>Title</b> & <script>alert(1)</script>",
    "Headphone hanger", "Print in place hinge test", "Modular pegboard", "Chess set, travel size",
  ];
  const DAY = 86400;
  const FIRST_ADDED = 1764500000;

  const params = new URLSearchParams(location.search);
  const kind = params.get("mock");
  document.documentElement.dataset.orcaTheme = params.get("theme") === "light" ? "light" : "dark";

  function picture(i) {
    const hue = (i * 47) % 360;
    const svg = `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 400 300"><rect width="400" height="300" fill="hsl(${hue} 22% 62%)"/>` +
      `<path d="M200 70l95 52v84l-95 52-95-52v-84z" fill="hsl(${hue} 45% 38%)"/><path d="M200 70l95 52-95 52-95-52z" fill="hsl(${hue} 50% 54%)"/></svg>`;
    return "data:image/svg+xml," + encodeURIComponent(svg);
  }

  let items = titles.map((title, i) => ({
    id: "mock:" + i, title, site: sites[i % sites.length].id, link: "https://www.printables.com/model/" + i,
    thumb: i % 7 === 6 ? "" : picture(i), added: FIRST_ADDED + ((i * 5) % titles.length) * DAY,
  }));
  if (kind === "many") items = Array.from({ length: 2000 }, (_, i) => ({ ...items[i % items.length], id: "mock:" + i }));
  if (kind === "empty" || kind === "broken") items = [];

  let removed = null;
  let send = () => {};
  const push = () => send({
    type: "favourites", items: items.slice(), sites,
    error: kind === "broken" ? "Your favourites file is damaged or from a newer version. It was left as it is." : "",
  });

  window.mockApp = {
    connect(callback) { send = callback; },
    receive(message) {
      console.log("to app", JSON.stringify(message));
      if (message.type === "favourite.remove") {
        removed = items.find((item) => item.id === message.id);
        items = items.filter((item) => item !== removed);
      } else if (message.type === "favourite.undo" && removed) {
        items = items.concat(removed);
        removed = null;
      }
      push();
    },
  };
})();
