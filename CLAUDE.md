# Project Rules

## Commit Messages

- Write commit messages in English.
- Commit messages must not carry attribution: do not add `Co-Authored-By`, `Generated with`, or any other attribution trailers; the message ends with the body.
- Short subject + itemized bullets: keep the subject short; list the body point by point, with each bullet also a short subject (ideally within 15 words); no long sentences or full-paragraph prose.

## Code Comments

- Comments in generated code must be concise and clear: state the function and how it is implemented; no background narrative, process records, or redundant decoration.
- Function comments use Doxygen format: `/** */` block comments + command markers such as `@param`/`@return`.
- Keep function comments within about 20 words where possible: what a function does is usually self-evident from its name; a comment states only what the name cannot tell (implementation approach, boundaries, side effects).

## Asset Discipline

- The presets/ preset snapshot is never committed (provided by the consumer; already ignored by .gitignore). rules/orca_field_labels.json and template/ are consumer-supplied the same way (ignored); the remaining rules/ files are this repo's authoritative assets.
