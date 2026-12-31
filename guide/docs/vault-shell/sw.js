// A service worker for the page of the vault's shell only (docs/vault-shell.md). QEMU runs in several threads that share
// memory, and a browser allows that only on a page with these two headers. GitHub Pages can't send them, so they are
// added here, to whatever the page loads from its own folder.

self.addEventListener("install", () => self.skipWaiting());
self.addEventListener("activate", (event) => event.waitUntil(self.clients.claim()));

async function withHeaders(request) {
  let response = await fetch(request);
  // "Not changed", since the browser has a copy. That copy may not have the headers, so get the file itself.
  if (response.status === 304) response = await fetch(request.url);
  if (response.type === "opaque" || response.type === "opaqueredirect") return response;
  const headers = new Headers(response.headers);
  headers.set("Cross-Origin-Opener-Policy", "same-origin");
  headers.set("Cross-Origin-Embedder-Policy", "require-corp");
  return new Response(response.body, { status: response.status, statusText: response.statusText, headers });
}

self.addEventListener("fetch", (event) => {
  if (new URL(event.request.url).origin === self.location.origin) event.respondWith(withHeaders(event.request));
});
