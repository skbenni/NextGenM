# Website

Static site for GitHub Pages (`.github/workflows/pages.yml` publishes this
folder on every push to `main`). Downloads and changelogs come live from the
GitHub releases. Accounts and the official list come from `ngm-central`:
put its HTTPS address into `config.js` (`api`) once it runs. Until then the
account page says that accounts aren't open yet.

Test locally: `python -m http.server 8092 -d site`, then start
`ngm-central --http 127.0.0.1:8091 --origin http://localhost:8092` and set
`api` to `http://127.0.0.1:8091`.
