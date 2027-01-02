# PDF engine comparison

`reader.pdf_comparison` compares PDFium with the experimental C++ PDF reader in
one process. The CTest target uses generated, self-contained files with classic
cross-reference tables or compressed cross-reference and object streams. The corpus contains an RGB scan, a two-page RGB and
monochrome scan, JPEG and Flate scans, a four-color orientation scan, a striped grayscale pattern at all four quarter turns, and the original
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
fallback and local outlines in `PREFER_NATIVE`. The tests also check pre-cancellation and source and pixel
limits, changes to the opened file, admission exceptions and decoded size mismatches.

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
transparency, arbitrary transforms, JPEG 2000, JBIG2 or general PDF parity. A future broader corpus should compare representative inputs and report
whole-page and local discrepancies. Do not silently downgrade an unsupported
page to a partial result. The [Ghent PDF Output Suite](https://gwg.org/resources/ghent-pdf-output-suite/)
is a potential external graphics corpus and has separate distribution terms.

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
