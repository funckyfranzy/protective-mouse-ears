// Offline-Speicher für die Steuer-Seite: einmal geladen, geht sie auch ohne Netz.
const CACHE = 'mausohren-v1';
const DATEIEN = ['./', './index.html', './manifest.webmanifest', './icon.svg', './icon-192.png', './icon-512.png'];

self.addEventListener('install', (e) => {
  e.waitUntil(caches.open(CACHE).then((c) => c.addAll(DATEIEN)));
  self.skipWaiting();
});

self.addEventListener('activate', (e) => {
  e.waitUntil(
    caches.keys().then((namen) => Promise.all(namen.filter((n) => n !== CACHE).map((n) => caches.delete(n))))
  );
  self.clients.claim();
});

self.addEventListener('fetch', (e) => {
  if (e.request.method !== 'GET') return;
  // Seite selbst: erst Netz (für Updates), sonst gespeicherte Version
  if (e.request.mode === 'navigate') {
    e.respondWith(
      fetch(e.request)
        .then((r) => {
          const kopie = r.clone();
          caches.open(CACHE).then((c) => c.put('./index.html', kopie));
          return r;
        })
        .catch(() => caches.match('./index.html'))
    );
    return;
  }
  // Alles andere (Icons, Schriften): erst Speicher, sonst Netz und merken
  e.respondWith(
    caches.match(e.request).then(
      (treffer) =>
        treffer ||
        fetch(e.request).then((r) => {
          if (r.ok || r.type === 'opaque') {
            const kopie = r.clone();
            caches.open(CACHE).then((c) => c.put(e.request, kopie));
          }
          return r;
        })
    )
  );
});
