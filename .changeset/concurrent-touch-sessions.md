---
'@shopify/draggable': minor
---

Adds an opt-in `concurrentTouch` option that runs one independent drag session
per touch pointer, so multiple people can drag different content blocks at the
same time. Each session owns its original source, mirror, candidate container
and canceled state; every sensor, drag and mirror event exposes a stable
`sessionId`. Grabbing a node (or an ancestor/descendant) already owned by
another session is rejected, hit testing ignores all session mirrors, and
container destruction or instance destruction only cancels the affected
sessions. Mouse and the default single touch behavior are unchanged.
