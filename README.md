# Пошукова система з паралельною індексацією та Ollama

Курсова робота з дисципліни «Паралельні обчислення».

## Можливості та архітектура

- паралельна індексація текстових файлів власним пулом потоків;
- інвертований індекс із 32 сегментами та `std::shared_mutex`;
- keyword search із розширенням запиту через локальну Ollama;
- REST API, WebSocket-повідомлення етапів, CLI та Web UI.

Під час індексації робочі потоки читають файли, нормалізують слова та додають
їх до індексу. Пошукові задачі обробляє серверний пул; звернення до Ollama
проходять послідовну FIFO-чергу. Готовий індекс доступний для паралельного читання.

Технології: C++20, CMake, Crow, cpr, nlohmann/json, Docker Compose, Ollama.

## Структура проєкту

| Каталог | Призначення |
|---|---|
| `src/` | Сервер, пул потоків, індекс, клієнт Ollama та CLI |
| `web/` | Браузерний клієнт |
| `tests/` | Тести ядра й контрольні документи |
| `tools/` | Підготовка даних, перевірка API, вимірювання та побудова графіків |
| `docs/` | Модель системи (Mermaid), протоколи та результати |

Детальна модель: [docs/architecture.md](docs/architecture.md).

## Дані та запуск

Потрібні Docker Engine з Docker Compose, доступ до інтернету для першого збирання
й завантаження моделі. Корпус потрібен для індексації, але не для запуску сервера.
Корпус і моделі не включаються до Git.

Зі свіжого клону виконайте з кореня репозиторію:

```bash
docker compose up
```

Без `.env`, `DATASET_PATH` і `--build` Compose збере відсутній образ,
запустить окремий сервіс `ollama`, дочекається його healthcheck та успішного
`ollama pull` у `ollama-init`, тоді запустить `search-engine`.
Завантаження моделі не означає попереднього завантаження її в RAM.
Порти 8080 і 11434 мають бути вільними. Після зміни коду або Dockerfile
наявний образ перебудовуйте через `docker compose up --build`.
Порожній `./data` дозволяє запуск Web UI; індексація без `.txt` повертає 500.
Автоматичного завантаження корпусу немає.

Формат корпусу: звичайні текстові файли з точним розширенням `.txt`
(нижній регістр), кожен файл — окремий документ. Обхід рекурсивний;
CSV/JSON-обгортка не потрібна. Рекомендовано UTF-8 з англійськими словами:
індексатор виділяє лише ASCII-літери й цифри. Архів треба розпакувати.

Корпус: [Text files from Gutenberg database / Zenodo](https://zenodo.org/records/3360392),
архів `D1.7GB.zip`:
2 808 текстових файлів, 1 704 387 067 байтів незжатого вмісту.

Завантажте архів зі сторінки Zenodo. Розпакування в новий каталог:

```text
python -B tools/prepare_dataset.py "D:/datasets/D1.7GB.zip" build/dataset
```

Скрипт створить `build/dataset/D1.7GB` і перевірить, що наявні файли не будуть
перезаписані. Можна також використати вже розпакований корпус поза репозиторієм.

Задайте `DATASET_PATH` як абсолютний шлях до наявного каталогу з `.txt`-файлами.
Для підготовленого вище корпусу в PowerShell:

```powershell
$env:DATASET_PATH = (Resolve-Path 'build/dataset/D1.7GB' -ErrorAction Stop).Path
docker compose up
```

У Bash:

```bash
export DATASET_PATH=/absolute/path/to/D1.7GB
docker compose up
```

Під час запуску init-сервіс
отримує модель `qwen2.5:0.5b`; це може тривати кілька хвилин.
Параметр `OLLAMA_MODEL` змінює модель для init-сервісу й сервера одночасно.
`SEARCH_THREADS` задає розмір серверного пулу (типово 8).
Каталог даних підключається лише для читання та повинен існувати.
Без `DATASET_PATH` використовується `./data`; файл `data/.gitkeep` зберігає
цей каталог у репозиторії. Він дозволяє початковий запуск без корпусу,
але індексація поверне помилку про відсутність `.txt`-файлів.
Для пошуку підключіть розпакований корпус або помістіть `.txt`-файли в `data/`;
вони виключені з Git. Неіснуючий явно заданий шлях зупиняє Compose.
Сервер стартує після успішного отримання моделі; стан цього кроку доступний
через `docker compose logs ollama-init`.

Сервер і Web UI: <http://localhost:8080>.
Спочатку побудуйте індекс (кількість потоків можна змінювати):

```bash
curl -X POST http://localhost:8080/api/index -H "Content-Type: application/json" -d '{"threads":4}'
curl http://localhost:8080/api/stats
curl http://localhost:8080/api/health
curl -X POST http://localhost:8080/api/search -H "Content-Type: application/json" -d '{"query":"sea adventure","mode":"keyword"}'
```

У PowerShell замість неоднозначного `curl` можна використати:

```powershell
Invoke-RestMethod http://localhost:8080/api/index -Method Post -ContentType 'application/json' -Body '{"threads":4}'
```

CLI у контейнері:

```bash
docker compose exec search-engine ./search "sea adventure"
```

Web UI використовує `/ws/search` і показує етапи розширення запиту, пошуку та
завершення. Для зупинки власної системи: `docker compose down`.
Том Ollama зберігається, доки його не видалено окремо.

## API та поведінка

### Контракт HTTP API та WebSocket

Джерело фактичної поведінки: src/main.cpp, src/SearchEngine.cpp,
src/SearchEngine.h та src/OllamaClient.cpp. Нижче описано реалізацію.
JSON-запити та JSON-відповіді мають кореневий тип object; HTTP JSON-відповіді
мають Content-Type: application/json; charset=utf-8. Надсилайте JSON із
Content-Type: application/json. Усі перелічені поля відповіді обов’язкові,
якщо явно не зазначено інше. Зайві поля запиту ігноруються.

| Метод і шлях | Запит / типи та обов’язковість | Успіх / типи полів | Помилки |
|---|---|---|---|
| GET / | Без тіла й параметрів | 200: HTML (string), Content-Type: text/html; charset=utf-8; файл WEB_ROOT/index.html, WEB_ROOT типово web | 500: звичайний текст (string) Web UI file is unavailable; це не JSON |
| GET /api/health | Без тіла й параметрів | 200: status: string = ok; ollama: boolean | Недоступність Ollama й винятки перевірки дають 200 з ollama = false |
| POST /api/index | object: threads: integer, обов’язкове, 1–256; типового значення немає | 200: status: string = ok; documents_indexed: integer; time_ms: number (мс побудови) | 400: невалідний JSON/object чи threads; 409: індекс зайнятий; 500: каталог/файли недоступні, немає .txt або інша помилка виконання |
| POST /api/search | object: query: string і mode: string, обидва обов’язкові, без типових значень; mode лише keyword | 200: results: array елементів object (схема нижче); time_ms: number | 400: невалідний JSON/object, query чи mode; 409: індекс не готовий/будується; 500: помилка виконання, зокрема читання snippet |
| GET /api/stats | Без тіла й параметрів | 200: documents: integer; index_build_time_ms: number; threads_used: integer; до першої побудови всі три значення 0 | 409: індекс будується; 500: інший std::exception; окремої перевірки введення для 400 немає |

query має бути непорожнім string завдовжки не більше 4096 байтів.
Для суто ASCII-запиту потрібна хоча б одна літера або цифра.
Наявність хоча б одного не-ASCII-байта також дозволяє пройти валідацію;
це не гарантує наявності пошукових токенів після ASCII-нормалізації.

Кожен елемент results: object із полями doc_id: string (відносний шлях із /),
score: integer (кількість різних знайдених термінів), snippet: string
(до 200 байтів вихідного рядка біля першого збігу, може бути порожнім).
Порожній результат — results: []. Обмеження кількості результатів і пагінації немає.
Невалідні UTF-8-послідовності під час JSON-серіалізації замінюються.
REST time_ms охоплює розширення, очікування черги Ollama, пошук і snippets,
але не очікування задачі в серверному пулі та не HTTP-передавання.

HTTP-помилки перелічених JSON-ендпоінтів мають тіло object із єдиним
обов’язковим полем error: string, наприклад {"error":"Index is not ready; build it before searching"}.
Відображення винятків: std::invalid_argument → 400, SearchConflict → 409,
решта std::exception → 500. Невідомі маршрути й помилки HTTP-фреймворку
не належать до цього JSON-контракту. GET / є описаним вище текстовим винятком.

WebSocket: GET /ws/search із HTTP Upgrade (успіх 101), потім текстові JSON-повідомлення.
Клієнт надсилає object {"query":"sea adventure"}: query: string, обов’язкове,
без типового значення, з тією самою валідацією, що й REST. mode не потрібне.
Бінарне повідомлення відхиляється через stage = error.

| Напрям / stage: string | Решта полів (усі обов’язкові) | Значення та порядок |
|---|---|---|
| Сервер → клієнт, query_expansion | data: object; data.original: string; data.expanded_terms: array елементів string | original — початковий query; expanded_terms — нормалізовані токени Ollama, при відмові/некоректній відповіді [] |
| Сервер → клієнт, keyword_search | data: object; data.results: array елементів object із doc_id: string, score: integer, snippet: string; data.time_ms: number | Та сама схема results; time_ms лише пошук, snippets і формування results після розширення |
| Сервер → клієнт, done | Інших полів немає, data відсутнє | Завершення успішного пошуку |
| Сервер → клієнт, error | data: object; data.error: string | Помилка валідації, неготовий/зайнятий індекс, повторний запит на зайнятому з’єднанні або помилка виконання |

Приклади окремих повідомлень:

    {"query":"sea adventure"}
    {"stage":"query_expansion","data":{"original":"sea adventure","expanded_terms":["ocean"]}}
    {"stage":"keyword_search","data":{"results":[],"time_ms":12.0}}
    {"stage":"done"}
    {"stage":"error","data":{"error":"Expected a text JSON message"}}

Успіх: query_expansion → keyword_search → done. Помилка може надійти
до першого етапу або після query_expansion; done після помилки цього запиту
не надсилається. Після Upgrade HTTP-коди 400/409/500 у повідомленнях відсутні;
error містить лише текст, без числового коду. Один пошук на з’єднання за раз;
повторний запит під час виконання отримує error, а попередній може завершитися.
Від’єднання клієнта не скасовує вже подану задачу.

ollama: true означає доступність /api/tags і точний збіг імені налаштованої
моделі; це не перевірка готовності індексу чи успішної генерації.
Відмова Ollama не є помилкою пошуку: застосовується початковий запит.
Після перезапуску сервера індекс треба побудувати знову.

### Контракт CLI

CLI (`src/search.cpp`) приймає рівно один позиційний аргумент — рядок запиту;
багатослівний запит беріть у лапки. Прапорців CLI немає. Він надсилає
`POST /api/search` із `query: string` та `mode: string = keyword`.
`SEARCH_URL` — базова HTTP-адреса без кінцевого `/`, типово
`http://localhost:8080`, якщо змінна не встановлена; порожнє значення
не підмінюється типовим. CLI в контейнері звертається до сервера в тому самому
контейнері. Приклад явного налаштування:

```bash
docker compose exec -e SEARCH_URL=http://localhost:8080 search-engine ./search "sea adventure"
```

Таймаут з’єднання CLI — 2 с, усього запиту — 600 с. stdout містить для кожного
результату `doc_id  score=N`, далі snippet і порожній рядок; останній рядок —
`Results: N; time: T ms` (текст, не JSON).
Код завершення 0 — успіх, включно з порожньою видачею; 2 — неправильна
кількість аргументів (usage у stderr); 1 — HTTP/мережева помилка або виняток
розбору відповіді. Для HTTP-помилки stderr містить
`Search failed (HTTP N): <тіло відповіді>`; при мережевій відмові N може бути 0.

Локальні приклади після POST /api/index (Bash):

    ./build/search "sea adventure"
    SEARCH_URL=http://localhost:8080 ./build/search "sea adventure"

Для PowerShell задайте $env:SEARCH_URL = 'http://localhost:8080' та запустіть
build/Release/search.exe 'sea adventure'.



Пошук виконується за будь-яким терміном початкового або розширеного запиту (OR).
`score` — кількість різних знайдених термінів; повтори не підвищують оцінку.
Сортування: спадання оцінки, потім відносний шлях. Фрагмент до 200 байтів
береться біля першого збігу. Документи й запити однаково розбиваються на
ASCII-літери та цифри з приведенням літер до нижнього регістру.
TF-IDF/BM25 і семантичний векторний пошук не застосовуються.


## Локальне збирання і перевірки

Потрібні CMake, Git і компілятор C++20. Перший запуск CMake отримує залежності.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTING=ON
cmake --build build --config Release --parallel 2
ctest --test-dir build -C Release --output-on-failure
```

Для перевірок ядра без завантаження бібліотек:

```bash
cmake -S . -B build/core-check -DBUILD_NETWORK_APPS=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build build/core-check --config Release
ctest --test-dir build/core-check -C Release --output-on-failure
```

Контракти API, WebSocket, CLI, конкурентні запити та відмови Ollama перевіряє
скрипт зі стандартною бібліотекою Python:

```bash
python tools/check_api.py --server build/search_server --cli build/search
```

Для Visual Studio шляхи — `build/Release/search_server.exe` і
`build/Release/search.exe`. Тест використовує локальний імітатор Ollama.
Роботу справжньої моделі перевіряйте через `/ws/search`: повідомлення
`query_expansion` містить фактично отримані слова.

Для локального сервера задайте `DATASET_PATH`, `OLLAMA_HOST`, `OLLAMA_MODEL`.
Типові значення: `data`, `http://localhost:11434`, `qwen2.5:0.5b`.
Порт можна змінити змінною `PORT` (типово 8080, діапазон 1–65535).
`SEARCH_THREADS` — 1–256, типово 8, незалежно від `threads` індексації.
Запускайте сервер із кореня репозиторію або задайте `WEB_ROOT`.

Перед локальним запуском запустіть Ollama й отримайте модель:

```bash
ollama serve
# В іншому терміналі:
ollama pull qwen2.5:0.5b
./build/search_server
# В іншому терміналі після POST /api/index:
./build/search "sea adventure"
SEARCH_URL=http://localhost:8080 ./build/search "sea adventure"
```

Для PowerShell і збірки Visual Studio:

```powershell
$env:DATASET_PATH = (Resolve-Path 'data').Path
.\build\Release\search_server.exe
# В іншому терміналі після POST /api/index:
$env:SEARCH_URL = 'http://localhost:8080'
.\build\Release\search.exe 'sea adventure'
```

## Git і перевірки перед комітом

Зміни групуються за однією завершеною метою; пов'язані тести й налаштування
збирання додаються разом із кодом. Перед фіксацією перевіряється проміжний
стан проєкту. Повідомлення оформлюються за Conventional Commits.

Необов'язкове встановлення наявних hooks для перевірки файлів і повідомлень:

```text
python -m pip install pre-commit
pre-commit install
pre-commit install --hook-type commit-msg
```

## Вимірювання та результати

[Фактичні вимірювання та графіки](docs/results/README.md).

Після запуску справжньої Ollama та сервера:

```bash
python tools/benchmark.py --dataset /absolute/path/to/D1.7GB --threads 1 2 3 4 --clients 1 2 4 8 --repeats 3
```

Для сервера на іншому порту задайте `--base http://localhost:8081`.
Скрипт спочатку прогріває корпус і модель, потім зберігає сирі повтори в
`docs/results/measurements.json`, `index.csv` і `throughput.csv`.
Для throughput використовується однаковий запит `astronomy telescope`;
до часу входять черга Ollama, генерація, пошук, фрагменти й HTTP.

Графіки будуються стандартним matplotlib:

```bash
python -m pip install matplotlib
python tools/plot_results.py
```

Збережена серія: 2 808 документів, 1 704 387 067 байтів; індексація з 1, 2, 3
та 4 потоками, навантаження з 1, 2, 4 та 8 клієнтами, по три повтори кожної
конфігурації. Перед серією виконано прогрівання, кеш файлової системи не
очищувався; використовувалася справжня Ollama. Для throughput кожен клієнт
виконує два запити; пропускна здатність — кількість завершених запитів,
поділена на тривалість усього повтору. На графіках наведено медіани та діапазон
мінімум–максимум, а не довірчі інтервали. Прискорення — T1/Tn,
ефективність — (T1/Tn)/n. Час індексації береться із серверного `time_ms`;
пошуковий throughput вимірюється клієнтом за повним HTTP-обміном.
Параметри середовища збережено в `docs/results/environment.json`.
Окрема контейнерна перевірка не включена до серії масштабованості.
Порядок запусків, стан кешів і фонове навантаження впливають на порівняння.
Після зміни корпусу або моделі оновіть протоколи й параметри середовища,
повторіть вимірювання та побудуйте графіки.

## Джерела

- [Introduction to Information Retrieval, Index construction](https://nlp.stanford.edu/IR-book/html/htmledition/index-construction-1.html).
- [Ollama: Generate a response](https://docs.ollama.com/api/generate).
- [Ollama: List models](https://docs.ollama.com/api/tags).
- [Crow](https://github.com/CrowCpp/Crow), [cpr](https://github.com/libcpr/cpr),
  [nlohmann/json](https://github.com/nlohmann/json), [Asio](https://github.com/chriskohlhoff/asio).
- [Zenodo: Text files from Gutenberg database](https://zenodo.org/records/3360392).
