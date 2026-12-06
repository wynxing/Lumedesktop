# Simplified-to-Traditional UI data

`core/ui/zh_convert_data.inc` is a compact subset of the cn→tw dictionaries
shipped in `ui/vendor/opencc-js.js` 1.4.2 (OpenCC data, Apache-2.0). The
license text is `opencc-data-LICENSE.txt`.

Kept data:

- every one-to-one simplified character from that converter
- phrases whose traditional form is not the character-by-character result,
  preferring entries of two or three characters, then four, until the static
  source stays within 180 KB
- the small Taiwan variant character and exception-phrase tables applied
  after the first conversion

Lookup is longest-prefix over those static tables. There is no JavaScript
runtime and no external dictionary file.
