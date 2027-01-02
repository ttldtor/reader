# PDF engine comparison

`reader.pdf_comparison` compares PDFium with the experimental C++ PDF reader in
one process. The CTest target uses generated, self-contained files with classic
cross-reference tables or compressed cross-reference and object streams. The corpus contains an RGB scan, a two-page RGB and
monochrome scan, JPEG, JPEG 2000 and Flate scans, a four-color orientation scan, a striped grayscale pattern at all four quarter turns, and the original
Reader vector fixture. Mixed examples add forms, images, multiple content
streams and the three-page sample from `samples/format-original.pdf`.

For each supported page the check compares source identity, title, page and
outline metadata, image dimensions, RGB allocation admission, maximum and mean
per-channel error. The generated scans allow a maximum channel error of 12 and
a mean channel error of 2.0. These bounds cover small decoder or sampling
differences. The four-color scan checks individual corner positions and allows
a mean difference of 12 for interpolation. Four non-square grayscale pages with
fractional dimensions at 144 DPI allow a mean difference of 8 per page. This is not a claim of pixel-identical
rendering for arbitrary images. The vector, composite and packed fixtures must
match byte for byte in `NATIVE_ONLY`. The shipped text sample allows a mean
error below 15 per page. Both engines must paint over 300 white pixels in the
first title band. A separate unsupported action fixture checks exact PDFium
fallback and local outlines in `PREFER_NATIVE`. A generated linearized
fixture checks the forward cross-reference layout in strict native mode
and compatibility selection in preferred mode. Both must match the default
raster. Compressed fixtures accept an end-of-line counted in the stream length
and reject other trailing data. The tests also check pre-cancellation and source and pixel
limits, changes to the opened file, admission exceptions and decoded size mismatches.
A file with an unused 32 MiB stream checks indexed rendering and selection at the
eager profile boundary. The four-channel JPEG cases check channel order and YCCK conversion before
comparing the complete raster. The standalone Fax, JBIG2 and Type 1 suites
cover generated bitstreams, glyphs, resource limits and cancellation.
The JPEG 2000 case checks raw and wrapped codestreams,
sample dimensions, cancellation and a complete PDF render.

The executable is also a local diagnostic. Its `--help` describes the command,
inputs, outputs, exit codes, and side effects in English and Russian. To compare
a separate supported local document, use `reader_pdf_comparison_tests --file FILE`.
On Windows with MSVC, the path is received as UTF-16 to preserve Unicode names.
The program prints page metadata, RGB differences and per-engine open and render
timings. The diagnostic does not establish a performance benchmark, and the
reported timings include one observation per operation. An unsupported native
file ends with an error. The diagnostic does not modify the supplied file, use a
network, or create a converter process. Fixtures are created under a unique
private temporary directory and removed on exit. A process killed externally may
leave its temporary directory behind.

The corpus covers selected inputs. It cannot establish typographic fidelity,
transparency, arbitrary transforms, general JPEG 2000 or JBIG2 support, or PDF parity. A future broader corpus should compare representative inputs and report
whole-page and local discrepancies. Do not silently downgrade an unsupported
page to a partial result. The [Ghent PDF Output Suite](https://gwg.org/resources/ghent-pdf-output-suite/)
is a potential external graphics corpus and has separate distribution terms.

## Repeating a private collection check

Use the same local list and unchanged files on both builds. Keep the list, book
contents, file names and raw logs outside the source tree. No external document
is required by CI. A practical sample uses up to 24 different PDFs per size
band (up to 2 MiB, over 2 to 12 MiB, over 12 to 32 MiB, over 32 to 512 MiB).
Record the directory selection and limits. A bounded sample cannot represent
all books or estimate support for every publisher.

1. Run `reader --inspect --pdf-engine pdfium FILE`, then repeat with
   `native` and `prefer-native`. Count successes and rejection categories by
   engine. Inspection checks the index only. An unsupported profile, a limit
   and an invalid file have different outcomes.
2. Use `openPdf` with each policy and `PageSource::renderPage` at 144 DPI
   with the default limits for the first page. Check admission, dimensions,
   page count, outline, source fingerprint and pixels against the default
   engine. Record fallback separately from strict native support.
3. For each accepted native file, run `reader_pdf_comparison_tests --file FILE`
   to compare all pages. Record the completed page count, per-channel error
   and any early failures. Keep the same DPI and input order between builds.
4. Measure first paint separately. Use the same optimized build settings,
   source DPI and page order. Open once per pass and request each page once
   without a viewport cache. Record open time, first page, median, 95th
   percentile and total render time. Compare dimensions and RGB checksums
   outside the timed interval. A fresh document does not imply cold disk I/O.
5. For interactive checks, give each run a fresh `--state-dir`. Hold the
   terminal geometry, cell size, page, zoom, fit mode and input sequence
   constant. Compare RGB crops with full resampling and SIXEL payloads with the
   baseline. Report page rendering, crop preparation and input-to-output times
   separately. A measured terminal byte stream does not establish a display
   refresh rate.

## Русская справка

Тест `reader.pdf_comparison` сравнивает два движка в одном процессе. Проверяются
сгенерированные RGB-сканы, двухстраничный документ с оттенками серого, JPEG, Flate и
документы с векторной графикой, формами и сжатыми объектами. Для последних
трёх примеров требуется точное совпадение. На каждой странице текстового
образца Reader средняя ошибка должна быть меньше 15, а в зоне заголовка
первой страницы должно быть больше 300 белых пикселей. Отдельный пример
проверяет переход на PDFium при открытии. Размеры, отпечаток, оглавление,
допуск памяти и ошибки пикселей сравниваются отдельно. Допустимая ошибка для
однотонных сканов — не более 12 на канал и 2 в среднем. Для четырёхцветного
скана отдельно проверяются углы и средняя ошибка до 12 из-за разницы в
интерполяции. Для полосатого скана при четырёх поворотах допустимо до 8 в среднем
на каждой странице. Корпус не доказывает полную
совместимость для произвольных изображений.

Запуск `reader_pdf_comparison_tests --file FILE` сравнивает существующий
локальный файл, не изменяя его. При неподдерживаемом формате собственный движок
сообщит об ошибке. Напечатанные времена не являются полноценным бенчмарком.
Временные файлы автоматических тестов удаляются при обычном завершении.

### Проверка локальной коллекции

Для обеих сборок используйте одинаковый список книг и отдельные каталоги
состояния. Файлы, их названия и сырые журналы храните вне репозитория.
Разделите выборку по размеру на группы до 2, 12, 32 и 512 МиБ. Сравните
`--inspect` во всех трёх режимах, затем отрисуйте первую страницу через
`PageSource::renderPage` при 144 DPI. Отдельно учитывайте строгий режим,
переход на PDFium и ошибки. Для поддерживаемых книг сравните все страницы
через `reader_pdf_comparison_tests --file FILE`. Для первой отрисовки откройте
документ заново и запросите каждую страницу один раз без кэша просмотра.
Сравните время открытия, первой страницы, медиану, 95-й процентиль и сумму
по всем страницам. Размеры и контрольные суммы RGB проверяйте вне замера.
Кэш файловой системы при этом может быть прогрет. При замере прокрутки сохраняйте
одинаковые размеры терминала и ячейки, страницу, масштаб и команды. Время
подготовки фрагмента и время до окончания вывода SIXEL измеряйте отдельно.
