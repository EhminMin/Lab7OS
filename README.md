# ChatRooms — лабораторна робота №7, варіант 6

ОС: Windows 11. Мова: C++17. Компілятор: MSVC (Visual Studio 2026, інструменти C++).

## Процеси та IPC

```
client A ─┐
client B ─┼─ TCP 127.0.0.1:50707 ── server.exe ── 2 анонімні канали ── history.exe
client C ─┘                             │                                  │
                              journal_server.csv                      history.csv
```

## Збирання та запуск

Усі команди виконуються з папки проєкту.

```powershell
.\build.bat
```

Сервер (сам запускає history.exe):

```powershell
.\bin\server.exe --port 50707
```

Кожен клієнт у власному вікні (`--id A`, `B`, `C`):

```powershell
.\bin\client.exe --port 50707 --id A
```

Клієнт показує зрозумілий текст. Щоб бачити рядки протоколу (`RES`, `EVT`), додайте `--debug`.

Тести T1–T6 (журнали у `out\tests`):

```powershell
powershell -ExecutionPolicy Bypass -File .\tests\run_tests.ps1
```

Дослід T7, обов'язковий (50 запитів) і додатковий (5000 запитів):

```powershell
powershell -ExecutionPolicy Bypass -File .\tests\run_bench.ps1
```

```powershell
powershell -ExecutionPolicy Bypass -File .\tests\run_bench.ps1 -Requests 5000 -Name bench_long
```

## Контракт TCP (клієнт — сервер)

UTF-8 рядки, поля через `;`, кінець повідомлення LF. Поля не містять `;`, CR, LF.
Запит до 512 байтів, відповідь або подія до 4096 байтів разом з LF.

```
REQ;<request_id>;<client_id>;<OP>;<arg>...
RES;<request_id>;OK;<data>...
RES;<request_id>;ERR;<code>
EVT;<type>;<data>...
```

`request_id` — додатне ціле (до 9 цифр), у межах з'єднання кожне наступне більше за попереднє.
`client_id` — A, B, C або L1…L10. Незавершений запит на з'єднанні один.

| Операція | Аргументи | Відповідь OK | Помилки |
|---|---|---|---|
| HELLO | — | `<client_id>` | DUPLICATE, BAD_REQUEST, BAD_STATE |
| JOIN | room | room | NOT_FOUND, CONFLICT |
| LEAVE | room | room | NOT_FOUND, CONFLICT |
| SEND | id;room;text | id | BAD_REQUEST, NOT_FOUND, CONFLICT, DUPLICATE, HELPER_ERROR |
| HISTORY | room | count;id;sender;text;… | NOT_FOUND, CONFLICT, HELPER_ERROR |
| PROBE | token | token | BAD_REQUEST, HELPER_ERROR |
| QUIT | — | BYE | — |

Невідома операція: `UNKNOWN_OP`. Будь-яка операція до HELLO: `BAD_STATE`.

Події: `EVT;JOIN;room;client`, `EVT;LEAVE;room;client`, `EVT;MESSAGE;id;room;sender;text`.

## Контракт анонімних каналів (сервер — HistoryService)

| Сервер надсилає | Служба відповідає |
|---|---|
| — (після запуску) | `READY;pid` |
| `APPEND;seq;id;room;sender;text` | `ACK;seq` або `ERR;seq;DUPLICATE` / `ERR;seq;IO` |
| `GET;seq;room` | `HIST;seq;count;id;sender;text…` |
| `PROBE;seq;token` | `ACK;seq;token` |
| закриття каналу (EOF) | завершення |

## Правила та обмеження

- Кімнати: `study`, `dev`. Текст: 1–80 символів і не більше 160 байтів.
- HISTORY повертає останні 20 повідомлень кімнати.
- Строк очікування відповіді служби та сервера: 10 с.
- Черга повільного клієнта: 64 повідомлення, тайм-аут запису 5 с, далі від'єднання.
- Служба історії не перезапускається: після її відмови SEND, HISTORY, PROBE повертають HELPER_ERROR.
- Дані зберігаються тільки на час одного запуску сервера.

## Порівняння API Windows і Linux

| Дія | Windows (використано) | Linux |
|---|---|---|
| Канал | `CreatePipe` | `pipe`, `pipe2` |
| Запуск процесу | `CreateProcessW` | `fork` + `exec` |
| Перенаправлення | `STARTF_USESTDHANDLES` | `dup2` |
| Заборона успадкування | `SetHandleInformation` | `FD_CLOEXEC`, `O_CLOEXEC` |
| Читання, запис | `ReadFile`, `WriteFile` | `read`, `write` |
| Кінець потоку | `ERROR_BROKEN_PIPE` | `read` повертає 0 |
| Закриття | `CloseHandle`, `closesocket` | `close` |
| Ініціалізація сокетів | `WSAStartup` / `WSACleanup` | не потрібна |
| Помилка сокета | `WSAGetLastError` | `errno` |
| Очікування процесу | `WaitForSingleObject` | `waitpid` |
| CPU та RAM | `GetProcessTimes`, `GetProcessMemoryInfo` | `clock_gettime`, `/proc/self/status` |

## Розподіл частин

| Студент | Файли |
|---|---|
| 1 | `src/server/server.cpp` |
| 2 | `src/client/client.cpp`, `src/common/net.h` |
| 3 | `src/history/history.cpp`, `src/server/history_link.h` |
| 4 | `src/loadtest/loadtest.cpp`, `src/common/logger.h`, `tests/` |
| усі | `src/common/protocol.h`, `README.md` |
