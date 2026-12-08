# Лабораторная работа № 6 — Монитор ресурсов процессов (вариант 16)

Служебная консольная утилита на C++17 для просмотра системных сведений, перечисления процессов и периодического мониторинга выбранного процесса с использованием Windows API (`CreateToolhelp32Snapshot`, `Process32First`, `Process32Next`, `GetProcessMemoryInfo`, `GetProcessTimes`), а также тестовый генератор нагрузки для воспроизводимых экспериментов.

---

## Структура папки

- `procmon.cpp` (`procmon.exe`) — утилита мониторинга процессов и системных ресурсов.
- `workload.cpp` (`workload.exe`) — управляемый тестовый процесс с тремя уровнями нагрузки (`low`, `medium`, `high`).
- `run_experiments.py` — автоматический запуск серий снимков, периодического наблюдения (`SEED = 1000` и `SEED = 8178`), проверки защищённых процессов и теста исчезновения процесса.
- `plot.py` — генерация SVG-графиков и архитектурной схемы из CSV-файлов.
- `results_snapshot.csv`, `results_watch_standard.csv`, `results_watch_individual.csv`, `results_disappear.csv` — исходные экспериментальные данные.

---

## Описание основных функций и модулей

### `procmon.cpp`
- `query_system_summary()` — сбор общих сведений о системе: имя узла (`GetComputerNameExA`), архитектура и число логических ядер CPU (`GetNativeSystemInfo`), объём и загрузка физической памяти (`GlobalMemoryStatusEx`), время работы системы (`GetTickCount64`).
- `query_single_process_metrics()` — открытие процесса (`OpenProcess` с правами `PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ` и резервным понижением прав), чтение `WorkingSetSize`, `PeakWorkingSetSize`, `PrivateUsage` (`GetProcessMemoryInfo`), пользовательского и ядерного времени CPU (`GetProcessTimes`), расчёт времени жизни процесса и закрытие дескриптора (`CloseHandle`).
- `enumerate_processes()` — создание снимка процессов (`CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)`), обход через `Process32First()` / `Process32Next()`, фильтрация по имени, сбор метрик и замер времени снимка через `QueryPerformanceCounter()`.
- `find_process_in_snapshot()` — поиск конкретного `PID` в снимке Toolhelp32 для контроля его существования и получения актуального числа потоков (`cntThreads`).
- `run_list_mode()` — вывод системной сводки и таблицы процессов (сортировка по убыванию `Working Set`) с опциональной записью статистики в CSV.
- `run_watch_mode()` — периодическое наблюдение за заданным `PID` с интервалом `--interval`, расчётом прироста `delta_cpu_ms`, замером времени опроса QPC и штатным завершением при исчезновении/выходе процесса (`GetExitCodeProcess() != STILL_ACTIVE` или отсутствие в снимке).
- `run_protected_test()` — проверка корректной обработки отказов доступа (`ERROR_ACCESS_DENIED`, `ERROR_INVALID_PARAMETER`) к защищённым системным процессам.
- `win32_error_text()` / `log_event()` — расшифровка кодов `GetLastError()` через `FormatMessageA()` и ведение журнала с временными метками.

### `workload.cpp`
- `worker_proc()` — рабочий поток тестового процесса: выделяет память, выполняет периодическую модификацию страниц и вычислительную нагрузку на базе `SEED`.
- `main()` — настройка профиля нагрузки (`low`: 1 поток / ~16 МБ; `medium`: 3 потока / ~64 МБ; `high`: 6 потоков / ~192 МБ), запуск потоков (`CreateThread`), ожидание заданной длительности (`--duration`) и корректное завершение (`WaitForMultipleObjects`, `CloseHandle`).

---

## Сборка

Требуется компилятор `g++` (MinGW-w64) с поддержкой C++17:

```powershell
g++ -std=c++17 -O2 -Wall -Wextra -static-libgcc -static-libstdc++ Lab6\procmon.cpp -o Lab6\procmon.exe -lpsapi
g++ -std=c++17 -O2 -Wall -Wextra -static-libgcc -static-libstdc++ Lab6\workload.cpp -o Lab6\workload.exe
```

---

## Инструкции по запуску

### 1. Просмотр списка процессов и системной информации
```powershell
.\Lab6\procmon.exe --list
```
С фильтрацией по имени и выводом только доступных процессов:
```powershell
.\Lab6\procmon.exe --list --filter chrome --accessible-only
```

### 2. Проверка обработки защищённых процессов
```powershell
.\Lab6\procmon.exe --test-protected --verbose
```

### 3. Периодическое наблюдение за выбранным процессом
Запуск тестовой нагрузки (например, средней на 10 секунд) и наблюдение за её PID:
```powershell
$p = Start-Process -FilePath .\Lab6\workload.exe -ArgumentList '--level','medium','--duration','10000','--seed','8178' -PassThru
.\Lab6\procmon.exe --watch-pid $p.Id --interval 250 --samples 10 --verbose
```

### 4. Параметры командной строки

**`procmon.exe`:**
- `--list` — снимок всех процессов и системных сведений (режим по умолчанию);
- `--watch-pid <pid>` — периодическое наблюдение за процессом с указанным `PID`;
- `--test-protected` — тест обработки отказов доступа к защищённым процессам;
- `--interval <ms>` — интервал опроса в мс (по умолчанию `250`);
- `--samples <n>` — количество отсчётов наблюдения (по умолчанию `12`);
- `--filter <substr>` — регистронезависимый фильтр по имени исполняемого файла;
- `--accessible-only` — отображать только доступные процессы;
- `--csv <file>`, `--config-name <str>`, `--run <n>` — экспорт замеров в CSV;
- `--log <file>`, `--verbose` — журналирование.

**`workload.exe`:**
- `--level <low|medium|high>` — уровень нагрузки (по умолчанию `low`);
- `--duration <ms>` — длительность работы в мс (по умолчанию `3500`);
- `--seed <n>` — зерно ГПСЧ (по умолчанию `8178`).

### 5. Автоматический прогон всех экспериментов и построение графиков
```powershell
.\.venv\Scripts\python.exe Lab6\run_experiments.py
.\.venv\Scripts\python.exe Lab6\plot.py
```
