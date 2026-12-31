// Reads models off a MakerWorld, Creality Cloud, Printables or Thingiverse page. The app runs this in the site's
// page when the user clicks Save or Import, and gets back what readSitePage() returns.
//
// This depends on how the sites build their pages, and they change that whenever they like. When Save or Import
// stops finding things, SITES below is the place to look. Checked against the live pages on 2026-12-12, except
// Printables: its pages could not be opened by a script, so that entry is not checked.
//
// The page can tamper with anything in here, so the app checks every field again (ModelFavourites.cpp).

const SITES = {
  makerworld: {
    model: /\/models\/(\d+)/,          // path of a model page, with its id
    links: 'a[href*="/models/"]',
    title: "",                         // where a card shows its title, when the link or picture doesn't carry it
    titleTail: / - Free 3D Print Model - MakerWorld$/,
    smallThumb: (url) => url.replace(/([?/,]w_)\d+/, (_, start) => start + "400"),
  },
  creality: {
    model: /\/model-detail\/([^/?#]+)/,
    links: 'a[href*="/model-detail/"]',
    title: ".model-info-title",
    titleTail: / STL & 3MF File for 3D Printing.*$/,
    // Model pages name the original picture, often over a megabyte.
    smallThumb: (url) => (/^https:[^?]+$/.test(url) ? url + "?x-oss-process=image/resize,w_400/ignore-error,1" : url),
  },
  printables: {
    model: /\/model\/(\d+)/,
    links: 'a[href*="/model/"]',
    title: "h5, h3",
    titleTail: / (by .+ )?\| (Download free STL model \| )?Printables\.com$/,
  },
  thingiverse: {
    model: /\/thing:(\d+)/,
    links: 'a[href*="/thing:"]',
    title: "",
    titleTail: / - Thingiverse$/,
  },
};

const MAX_CARDS = 500;
const MAX_TEXT = 300;
const MAX_URL = 1000;
const CARD_DEPTH = 8; // how far up from a link its card can be

function tidy(text) {
  return String(text || "").replace(/\s+/g, " ").trim().slice(0, MAX_TEXT);
}

function pictureUrl(img, site) {
  // Lazy pictures hold a data: placeholder until they scroll into view.
  const candidates = [img.currentSrc, img.src, img.dataset.src].filter((url) => /^https:\/\//.test(url || ""));
  const url = candidates[0] || "";
  return (site.smallThumb ? site.smallThumb(url) : url).slice(0, MAX_URL);
}

function modelKey(url, site) {
  const match = site.model.exec(url || "");
  return match ? match[1] : "";
}

// The biggest element around a link that still holds this one model and no other.
function cardAround(link, key, site) {
  let card = link;
  for (let up = link.parentElement, depth = 0; up && depth < CARD_DEPTH; up = up.parentElement, depth++) {
    const others = [...up.querySelectorAll(site.links)].some((other) => modelKey(other.href, site) !== key);
    if (others || up === document.body) break;
    card = up;
  }
  return card;
}

function cardTitle(card, links, site) {
  const named = site.title && card.querySelector(site.title);
  if (named && tidy(named.textContent)) return tidy(named.textContent);
  for (const link of links) {
    const text = tidy(link.getAttribute("title")) || tidy(link.innerText);
    if (text) return text;
  }
  const img = card.querySelector("img[alt]");
  return img ? tidy(img.alt).replace(/^Preview for /, "") : "";
}

function readCards(site) {
  const byModel = new Map();
  for (const link of document.querySelectorAll(site.links)) {
    const key = modelKey(link.href, site);
    const shown = link.getClientRects().length > 0 && !link.closest("header, footer, nav");
    if (!key || !shown) continue;
    if (!byModel.has(key)) {
      if (byModel.size >= MAX_CARDS) break;
      byModel.set(key, []);
    }
    byModel.get(key).push(link);
  }
  return [...byModel].map(([key, links]) => {
    const card = cardAround(links[0], key, site);
    const img = [...card.querySelectorAll("img")].find((candidate) => pictureUrl(candidate, site));
    return {
      title: cardTitle(card, links, site),
      link: links[0].href.slice(0, MAX_URL),
      thumb: img ? pictureUrl(img, site) : "",
    };
  });
}

function readModel(site) {
  const meta = (name) => {
    const tag = document.querySelector(`meta[property="og:${name}"], meta[name="og:${name}"]`);
    return tag ? tag.content : "";
  };
  // These sites swap pages without reloading, and the og: tags may still describe the page before this one.
  const fresh = modelKey(meta("url"), site) === modelKey(location.href, site);
  const heading = document.querySelector("h1");
  const title = (fresh && meta("title")) || (heading && heading.textContent) || document.title;
  let thumb = fresh ? meta("image") : "";
  if (!/^https:\/\//.test(thumb)) {
    const width = (img) => img.getBoundingClientRect().width;
    const largest = [...document.images].sort((a, b) => width(b) - width(a))[0];
    thumb = largest ? pictureUrl(largest, site) : "";
  }
  return {
    title: tidy(title).replace(site.titleTail, ""),
    thumb: (site.smallThumb ? site.smallThumb(thumb) : thumb).slice(0, MAX_URL),
  };
}

function readSitePage(mode, siteId) {
  const site = SITES[siteId];
  if (!site) return null;
  return mode === "cards" ? { cards: readCards(site) } : readModel(site);
}
