# Модель системи

Діаграми відображають реалізовані компоненти. Код Mermaid відображається GitHub.

## Варіанти використання

```mermaid
flowchart LR
    A["«actor»<br/>Оператор"]
    U["«actor»<br/>Користувач CLI / Web UI"]
    subgraph System[Пошукова система]
        H([Перевірити стан])
        I([Побудувати індекс])
        S([Переглянути статистику])
        R([Пошук через REST])
        W([Пошук із трансляцією етапів])
        E([Розширити запит])
    end
    A --- H
    A --- I
    A --- S
    U --- R
    U --- W
    R -. «include» .-> E
    W -. «include» .-> E
    E --- O["«actor»<br/>Ollama"]
```

## Класи

```mermaid
classDiagram
    class ThreadPool {
        +add_task(task)
        +wait_all()
        +pause()
        +resume()
        +stop_immediately()
    }
    class InvertedIndex {
        -Shard[32] shards
        -hash(term) uint64
        +tokenize(text) vector
        +add_document(id, text)
        +search(terms) Scores
    }
    class Shard {
        -shared_mutex mutex
        -TermTable terms
    }
    class TermTable {
        -Node*[] buckets
        -size_t size
        +get_or_insert(term, hash) postings
        +find(term, hash) postings
        -rehash()
    }
    class Node {
        -string term
        -uint64 hash
        -DocumentId[] postings
        -Node* next
    }
    class SearchEngine {
        -shared_mutex state_mutex
        -documents
        +build(threads) IndexStats
        +stats() IndexStats
        +require_ready()
        +search(terms) SearchResult[]
    }
    class OllamaClient {
        -host
        -model
        +available() bool
        +expand(query) vector
    }
    class SocketSession {
        -mutex
        -connection
        -busy
        +send(message)
    }
    SearchEngine *-- InvertedIndex
    InvertedIndex *-- Shard
    Shard *-- TermTable
    TermTable *-- Node
    SearchEngine ..> ThreadPool : пул побудови
    OllamaClient *-- ThreadPool : FIFO, один потік
```

Маршрути й оркестрація розміщені в `main.cpp`; окремого класу `SearchServer`
немає. Пул клієнтських задач відокремлений від тимчасового пулу побудови
та однопотокової черги Ollama.

## Перевірка стану

```mermaid
sequenceDiagram
    actor Operator
    participant API
    participant OllamaClient
    participant Ollama
    Operator->>API: GET /api/health
    API->>OllamaClient: available()
    OllamaClient->>Ollama: GET /api/tags (таймаут)
    Ollama-->>OllamaClient: список моделей / помилка
    OllamaClient-->>API: true / false
    API-->>Operator: 200, status і ollama
```

## Побудова індексу

```mermaid
sequenceDiagram
    actor Operator
    participant API
    participant Engine as SearchEngine
    participant Pool as ThreadPool N
    participant Files as Файлова система
    participant Index as Новий InvertedIndex
    Operator->>API: POST /api/index {threads:N}
    API->>Engine: build(N)
    Engine->>Engine: спроба ексклюзивного блокування
    Engine->>Files: знайти й відсортувати .txt
    loop Кожен документ
        Engine->>Pool: додати задачу
    end
    par Робочі потоки
        Pool->>Files: прочитати документ
        Pool->>Index: tokenize і add_document
    end
    Engine->>Pool: wait_all()
    Pool-->>Engine: завершення / виняток
    Engine->>Engine: опублікувати повний індекс і статистику
    Engine-->>API: IndexStats
    API-->>Operator: documents_indexed, time_ms
```

При зайнятому індексі повертається `409`. При помилці читання зберігається
попередній індекс, а новий не публікується.

## Статистика

```mermaid
sequenceDiagram
    actor Operator
    participant API
    participant Engine as SearchEngine
    Operator->>API: GET /api/stats
    API->>Engine: stats()
    alt Індекс перебудовується
        Engine-->>API: SearchConflict
        API-->>Operator: 409
    else Стан доступний
        Engine-->>API: documents, time, threads
        API-->>Operator: 200, JSON
    end
```

## Пошук REST / CLI та розширення запиту

```mermaid
sequenceDiagram
    actor User
    participant CLI
    participant API
    participant Workers as Серверний ThreadPool
    participant Queue as FIFO OllamaClient
    participant Ollama
    participant Engine as SearchEngine
    User->>CLI: search "query"
    CLI->>API: POST /api/search
    API->>Engine: require_ready()
    API->>Workers: задача пошуку
    Workers->>Queue: expand(query)
    Queue->>Ollama: POST /api/generate, stream=false
    Ollama-->>Queue: JSON зі словами / помилка
    Queue-->>Workers: expanded_terms / порожній список
    Workers->>Engine: search(original + expanded)
    Engine-->>Workers: відсортовані результати
    Workers-->>API: results і time_ms
    API-->>CLI: JSON
    CLI-->>User: документи, оцінки, фрагменти
```

Невдала генерація не скасовує пошук за початковим запитом. Черга виконує
один запит до LLM за раз; інші клієнтські задачі можуть виконувати пошук.

## Пошук WebSocket / Web UI

```mermaid
sequenceDiagram
    actor User
    participant UI as Web UI
    participant WS as /ws/search
    participant Workers as Серверний ThreadPool
    participant LLM as OllamaClient
    participant Engine as SearchEngine
    User->>UI: ввести запит
    UI->>WS: JSON query
    WS->>Engine: require_ready()
    WS->>Workers: задача зі станом з'єднання
    Workers->>LLM: expand(query)
    LLM-->>Workers: expanded_terms
    Workers-->>UI: query_expansion
    Workers->>Engine: search(terms)
    Engine-->>Workers: результати
    Workers-->>UI: keyword_search
    Workers-->>UI: done
    UI-->>User: результати й завершені етапи
```

## Розширення запиту

```mermaid
sequenceDiagram
    participant Workers as Клієнтська задача
    participant Queue as FIFO OllamaClient
    participant Ollama
    Workers->>Queue: expand(query), поставити в чергу
    Queue->>Queue: дочекатися одного виконавця
    Queue->>Ollama: POST /api/generate (JSON)
    alt Коректна відповідь
        Ollama-->>Queue: response з expanded_terms
        Queue->>Queue: перевірити й нормалізувати слова
        Queue-->>Workers: expanded_terms
    else Відмова, таймаут або некоректний JSON
        Ollama-->>Queue: помилка
        Queue-->>Workers: порожній список, початковий запит зберігається
    end
```

## Розгортання

```mermaid
flowchart LR
    Browser[Браузер] -->|HTTP / WebSocket :8080| Server
    CLI[CLI search] -->|HTTP :8080| Server
    subgraph Compose[Docker Compose network]
        Server[search-engine: Crow + C++ core]
        Ollama[ollama :11434]
        Init[ollama-init: pull model]
        Init --> Ollama
        Server -->|HTTP| Ollama
    end
    Corpus[(Корпус на хості)] -->|read-only bind /data| Server
    Models[(named volume ollama_data)] --- Ollama
```

Ollama перевіряється healthcheck. Init-сервіс отримує вибрану модель,
після успішного завершення стартує сервер. Індекс зберігається в RAM сервера.
