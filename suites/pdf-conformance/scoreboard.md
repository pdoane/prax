# pdf-conformance scoreboard

The cases that a plain run passes, by part of the suite, and the rate. The run writes this table, and
the diff of a change to it is what the change did.

| Part            |     Cases | Passing |
|-----------------|----------:|--------:|
| prax PDF/UA-2   |   536/536 |  100.0% |
| docs PDF/UA-2   |     30/30 |  100.0% |
| prince PDF/UA-2 |     16/16 |  100.0% |
| wpt PDF/UA-2    |   199/199 |  100.0% |
| prax PDF/A-4    |   536/536 |  100.0% |
| docs PDF/A-4    |     30/30 |  100.0% |
| prince PDF/A-4  |     16/16 |  100.0% |
| wpt PDF/A-4     |   199/199 |  100.0% |
| **total**       | 1562/1562 |  100.0% |

Of the 781 documents validated as PDF/UA-2, 444 claim it, and 337 do not, as they lack what only their
producer gives: a title, a language, alternate text for figures, or one caption for a table.

The rules that the documents fail, with how many fail each, and the first of them:

- PDF/UA-2 5-1 (337): prax/css-tables/caption-position.html, prax/css-tables/caption-side.html, prax/html-04-the-elements-of-html/canvas-alpha.html, ...
- PDF/UA-2 8.11.1-1 (167): prince/campaign/letter.html, prince/digte/digte.html, prince/invoice-plain/index.html, ...
- PDF/UA-2 8.11.2-1 (167): prince/campaign/letter.html, prince/digte/digte.html, prince/invoice-plain/index.html, ...
- PDF/UA-2 8.2.5.27-1 (2): prax/css-tables/caption-position.html, prax/css-tables/caption-side.html
- PDF/UA-2 8.2.5.28.2-1 (62): prax/html-04-the-elements-of-html/canvas-alpha.html, prax/html-04-the-elements-of-html/canvas-arcs.html, prax/html-04-the-elements-of-html/canvas-bitmaprenderer.html, ...
- PDF/UA-2 8.4.4-1 (214): prince/campaign/letter.html, prince/catalogue/Cover.html, prince/catalogue/PrinceCatalogue.html, ...
- PDF/UA-2 Table 5. Table-Caption-1 (2): prax/css-tables/caption-position.html, prax/css-tables/caption-side.html
