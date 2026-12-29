# Инструменты разработчика

Полный каталог и требования: [Developer guide](developers.md).

## Контракты восстановления 0.10.0

`tools/ci/recovery_0100.py` — внутренняя библиотека фиксированного Debug recovery
workflow: проверяет метаданные producer, сохранённую квалификацию, допустимые пути
и Ninja link-pool edges.
Она не скачивает файлы, не собирает и не запускает Reader.
`python tools/ci/test_recovery_0100.py` проверяет положительные и отрицательные
случаи; `--help` показывает справку unittest без запуска тестов.
Подробнее: [восстановление релиза](releasing.ru.md).


Химическая нотация включается через `READER_ENABLE_NATIVE_CHEMISTRY=ON`; см. [компонент и проверки](chemistry.ru.md).
