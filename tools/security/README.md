# Security tools

Install the YAML parser with its pinned distribution hashes before checking workflows.

    python -m pip install --require-hashes -r tools/security/requirements.txt
    python tools/security/check_workflows.py
    python tools/security/test_supply_chain.py

The checker reads workflows, composite actions and the explicit job permission
policy in .github/security-permissions.json. External actions require complete
commit SHA pins. Checkouts must disable credential persistence. Workflow defaults
must grant read access to contents with no write grants. Job-level writes require
an entry in the policy. Review each new exception with the workflow that needs it.
The parser rejects duplicate mapping keys. It does not execute workflow scripts
or inspect the internals of pinned actions.

Inspect repository protections through an already authenticated GitHub CLI.

    python tools/security/repository_settings.py --repository ttldtor/reader --output NEW_REPORT.json

This makes two read-only metadata requests. It never requests secret contents,
documents or alert payloads and changes no settings. The report distinguishes
enabled, disabled and unknown. GitHub may hide security settings from a token
without administrative visibility. Exit 1 preserves this uncertainty and must
not be interpreted as evidence that a feature is disabled. The tool rejects
an existing output path. Help is available before working inputs or dependencies
are required.

Successful release workflows request GitHub artifact attestations for the exact
archive bytes after checksum validation. The main release pipeline waits for
attestation success before creating or publishing its release. Reader's retained
recovery workflows also attest their verified draft archives before the job
completes. This change does not add attestations to historical releases.
Attestations identify the signing workflow and its source context. Verify that
context against the expected repository and release qualification record.

    gh attestation verify .\archive.zip --repo ttldtor/reader

Local tests validate workflow configuration and failure handling. An actual
GitHub OIDC signing run and downloaded release verification are separate release
checks. A SHA pin identifies reviewed action code, while updates still require
review. Repository administrators control private reporting and secret
protection. The scripts do not enable these services.

Primary references are [GitHub workflow hardening](https://docs.github.com/en/actions/reference/security/secure-use),
[artifact attestations](https://docs.github.com/en/actions/how-tos/secure-your-work/use-artifact-attestations/use-artifact-attestations)
and the [repository REST API](https://docs.github.com/en/rest/repos/repos).

## Русская справка

Установите YAML-парсер с проверкой фиксированных SHA-256, затем выполните локальную
проверку workflows и офлайн-тесты командами выше. Утилита проверяет полные SHA-пины
Actions, запрет сохранения checkout credentials, разрешения только на чтение
по умолчанию и явный список разрешённых записей для отдельных jobs.
Дублирующиеся ключи YAML запрещены. Проверка не выполняет workflows.

Утилита repository_settings.py использует существующую авторизацию gh и два GET
запроса к github.com. Она читает только метаданные включения secret scanning,
push protection и private vulnerability reporting. Секреты, документы и содержимое
алертов не запрашиваются. Настройки не изменяются. В новый JSON записывается
enabled, disabled или unknown. Unknown означает недостаток доказательств, включая
ограниченную видимость токена. Коды завершения и все параметры описаны в --help.
Существующий JSON не перезаписывается.

Основные релизные workflows требуют успешной аттестации точных байтов архивов
после проверки контрольных сумм. Исторические выпуски автоматически не получают
аттестацию. Локальные тесты проверяют конфигурацию. Реальное подписание OIDC
и проверка скачанного выпуска требуют отдельного успешного запуска на GitHub.
