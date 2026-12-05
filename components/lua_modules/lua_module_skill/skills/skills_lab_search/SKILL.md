---
{
  "name": "skills_lab_search",
  "description": "Search Skills and Apps from the ESP-Skill hub by keywords and advanced filters, then guide the user to download a selected Skill or App with skills_lab_downloader."
}
---

# Skills Lab Search

Search the ESP-Claw Skill hub with the `http` Lua module; if it is unavailable, tell the user to enable it and stop. Call the API directly and never scrape the web UI.

## Query

```text
https://skills-lab.esp-claw.com/api/search?q=<url_encoded_query>[&featured=true]
```

- Ask for keywords when the user gave none. Prefer English keywords.
- Filters, combinable with free text: tag `t:"info"`, peripheral `p:"display"`, category `c:"utility"`. Use them only when asked or clearly implied, keep their syntax exactly, and URL encode the whole `q` value: `bilibili fans t:"info"` becomes `q=bilibili+fans+t%3A%22info%22`.
- Add `featured=true` when the user wants featured packages only.
- To list everything, request only featured packages without `q`, present them, and ask for narrower criteria.
- Available tag, peripheral and category values are in `https://skills-lab.esp-claw.com/raw/tags.json`.

## Results

Present the best matches with title, `kind` (`skill` or `app`), exact `id`, and a short description. Filter by `kind` when the user wants one type; never guess a missing kind or derive an id from a title, because App and Skill ids can overlap. With no results, suggest a broader query, fewer filters, or `tags.json`.

Results are only candidates. When the user picks one, activate `skills_lab_downloader` with the exact `kind` and `id`.
