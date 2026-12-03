# Example

This directory contains an example project that uses go-i18n.

```
go run main.go
```

Then open http://localhost:8080 in your web browser.

You can customize the template data and locale via query parameters like this:
http://localhost:8080/?name=Nick&unreadEmailCount=2
http://localhost:8080/?name=Nick&unreadEmailCount=2&lang=es

The `OrderSummary` message declares a parameter contract (`i18n.MessageContract`):
its English and Spanish translations and every plural branch are statically
checked against the same contract while loading, and the template data is
validated before rendering. See `main.go` and `active.*.toml`.
