// The Favourites page of the Models tab. The app owns the list, this only shows it and says what was clicked.
// Titles, links and pictures were read off other people's sites, so they are only ever set as text or as an
// image address, never as HTML. Opening a favourite sends its id, the app looks the link up itself.

const CARDS_PER_STEP = 60;
const TOAST_MS = 8000;
const PICTURE_MARGIN = "600px";

const query = new URLSearchParams(location.search);
const inApp = Boolean(window.orca);
const mocked = !inApp && query.has("mock");

const $ = (id) => document.getElementById(id);
const collator = new Intl.Collator(undefined, { sensitivity: "base", numeric: true });
const dateFormat = new Intl.DateTimeFormat(undefined, { day: "numeric", month: "short", year: "numeric" });

const state = { items: [], sites: [], site: "", search: "", sort: "added" };
let shown = [];   // the filtered list
let drawn = 0;    // how many of it have a card
let toastTimer = 0;

function post(message) {
  if (inApp) window.orca.postMessage(message);
  else if (mocked) window.mockApp.receive(message);
}

// Pictures far from the view give their memory back. A few hundred of them would otherwise stay decoded.
const pictures = new IntersectionObserver((entries) => {
  for (const { target, isIntersecting } of entries) {
    const img = target.querySelector("img");
    if (isIntersecting) {
      img.src = target.dataset.address;
    } else {
      img.removeAttribute("src");
      target.classList.add("no-picture");
    }
  }
}, { rootMargin: PICTURE_MARGIN });

const bottom = new IntersectionObserver((entries) => {
  if (entries.some((entry) => entry.isIntersecting)) drawMore();
}, { rootMargin: PICTURE_MARGIN });

function siteName(id) {
  const site = state.sites.find((candidate) => candidate.id === id);
  return site ? site.name : id;
}

function usablePicture(address) {
  return address.startsWith("https://") || (mocked && address.startsWith("data:image/"));
}

function makeCard(item) {
  const card = $("card").content.firstElementChild.cloneNode(true);
  const picture = card.querySelector(".card-picture");
  const img = card.querySelector("img");
  card.dataset.id = item.id;
  card.querySelector(".card-title").textContent = item.title;
  card.querySelector(".card-about").textContent =
    siteName(item.site) + (item.added ? ", " + dateFormat.format(new Date(item.added * 1000)) : "");
  card.querySelector(".card-open").title = item.title;
  card.querySelector(".card-remove").setAttribute("aria-label", "Remove " + item.title + " from favourites");

  picture.dataset.site = siteName(item.site);
  picture.classList.add("no-picture");
  if (usablePicture(item.thumb)) {
    picture.dataset.address = item.thumb;
    img.addEventListener("load", () => picture.classList.remove("no-picture"));
    img.addEventListener("error", () => picture.classList.add("no-picture"));
    pictures.observe(picture);
  }
  return card;
}

function drawMore(count = CARDS_PER_STEP) {
  const next = shown.slice(drawn, drawn + count);
  if (!next.length) return;
  $("grid").append(...next.map(makeCard));
  drawn += next.length;
  // The observer only speaks up on a change, and one step may not fill a tall window.
  bottom.unobserve($("more"));
  if (drawn < shown.length) bottom.observe($("more"));
}

function drawFilters() {
  const counts = new Map();
  for (const item of state.items) counts.set(item.site, (counts.get(item.site) || 0) + 1);
  if (state.site && !counts.has(state.site)) state.site = "";
  const choices = [{ id: "", name: "All", count: state.items.length }]
    .concat(state.sites.filter((site) => counts.has(site.id)).map((site) => ({ ...site, count: counts.get(site.id) })));

  const focused = document.activeElement && document.activeElement.dataset.site;
  $("filters").replaceChildren(...choices.map((choice) => {
    const button = document.createElement("button");
    const count = document.createElement("span");
    button.type = "button";
    button.className = "filter";
    button.dataset.site = choice.id;
    button.setAttribute("aria-pressed", String(choice.id === state.site));
    count.textContent = choice.count;
    button.append(choice.name, count);
    return button;
  }));
  if (focused !== undefined) {
    const again = [...$("filters").children].find((button) => button.dataset.site === focused);
    if (again) again.focus();
  }
}

// `keepPlace` for changes the user made inside the list, so it doesn't jump back to the top.
function draw(keepPlace = false) {
  const scroll = keepPlace ? window.scrollY : 0;
  const count = keepPlace ? Math.max(drawn + 1, CARDS_PER_STEP) : CARDS_PER_STEP;
  const words = state.search.toLocaleLowerCase().split(/\s+/).filter(Boolean);
  shown = state.items.filter((item) => {
    const text = (item.title + " " + siteName(item.site)).toLocaleLowerCase();
    return (!state.site || item.site === state.site) && words.every((word) => text.includes(word));
  });
  shown.sort(state.sort === "title" ? (a, b) => collator.compare(a.title, b.title) : (a, b) => b.added - a.added);

  pictures.disconnect();
  drawn = 0;
  $("grid").replaceChildren();
  drawFilters();
  drawMore(count);

  const any = state.items.length > 0;
  $("bar").hidden = !any;
  $("empty").hidden = any;
  $("nothing").hidden = !any || shown.length > 0;
  window.scrollTo(0, scroll);
}

function drawSites() {
  $("open-sites").replaceChildren(...state.sites.map((site) => {
    const button = document.createElement("button");
    button.type = "button";
    button.className = "btn";
    button.textContent = "Open " + site.name;
    button.addEventListener("click", () => post({ type: "site.open", site: site.id }));
    return button;
  }));
}

function showToast(text) {
  $("toast-text").textContent = text;
  $("toast").hidden = false;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => { $("toast").hidden = true; }, TOAST_MS);
}

function removeFavourite(card) {
  const item = state.items.find((candidate) => candidate.id === card.dataset.id);
  if (!item) return;
  const next = card.nextElementSibling || card.previousElementSibling;
  if (next) next.querySelector(".card-open").focus({ preventScroll: true });
  // Taken out here at once, so the list doesn't jump back to the top. The app's answer is the same list.
  state.items = state.items.filter((candidate) => candidate !== item);
  shown = shown.filter((candidate) => candidate !== item);
  drawn--;
  pictures.unobserve(card.querySelector(".card-picture"));
  card.remove();
  drawFilters();
  if (!shown.length) draw();
  post({ type: "favourite.remove", id: item.id });
  showToast("Removed " + item.title);
}

function sameItems(items) {
  return items.length === state.items.length &&
    items.every((item, i) => item.id === state.items[i].id && item.title === state.items[i].title && item.thumb === state.items[i].thumb);
}

function receive(message) {
  if (!message || typeof message !== "object") return;
  if (message.type === "favourites") {
    const items = Array.isArray(message.items) ? message.items : [];
    const unchanged = sameItems(items) && state.sites.length > 0;
    state.items = items;
    state.sites = Array.isArray(message.sites) ? message.sites : [];
    $("problem").textContent = message.error || "";
    $("problem").hidden = !message.error;
    if (unchanged) return;
    drawSites();
    draw(true);
  }
}

$("grid").addEventListener("click", (event) => {
  const card = event.target.closest(".card");
  if (!card) return;
  if (event.target.closest(".card-remove")) removeFavourite(card);
  else if (event.target.closest(".card-open")) post({ type: "favourite.open", id: card.dataset.id });
});

$("filters").addEventListener("click", (event) => {
  const button = event.target.closest(".filter");
  if (!button) return;
  state.site = button.dataset.site;
  draw();
});

$("search").addEventListener("input", (event) => { state.search = event.target.value; draw(); });
$("sort").addEventListener("change", (event) => { state.sort = event.target.value; draw(); });

$("clear").addEventListener("click", () => {
  state.search = $("search").value = "";
  state.site = "";
  draw();
  $("search").focus();
});

$("undo").addEventListener("click", () => {
  $("toast").hidden = true;
  post({ type: "favourite.undo" });
});

if (inApp) {
  window.orca.onMessage(receive);
  post({ type: "ready" });
} else if (mocked) {
  // ?mock, ?mock=empty, ?mock=broken, &theme=light: to look at the page in a normal browser.
  const script = document.createElement("script");
  script.src = "mock.js";
  script.onload = () => {
    window.mockApp.connect(receive);
    post({ type: "ready" });
  };
  document.body.append(script);
}
