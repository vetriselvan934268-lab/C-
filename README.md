# Smart Electricity Consumption Analysis and Bill Prediction System

A responsive electricity dashboard for recording meter readings, calculating progressive-slab bills, analyzing saved consumption, and estimating future usage. The browser sends inputs to a C++ HTTP API. The C++ service validates and calculates values; SQLite stores readings and bills.

The interface follows the supplied module references: blue-and-white sections, light-blue input panels, green success results, slab breakdown tables, and responsive layouts.

## Features

- **Input & data management:** calculate differences, monthly averages, and percentage changes; save, reload, and delete consumption readings.
- **Bill calculator:** calculates progressive slabs, fixed charges, 5% electricity duty on energy charge, and other charges in C++; bill history is saved only when requested.
- **Consumption analysis:** actual SQLite records power the monthly summary, comparison table, bar chart, and trend chart. Empty history is shown as an empty state, never as sample data.
- **Bill prediction:** accepts manual units or estimates from up to six saved months. The historical method is a simple linear trend, not a trained machine-learning model; results are clearly marked as estimates.
- **Energy-saving suggestions:** general tips plus a usage note derived from saved readings when sufficient history exists.
- **Local persistence:** `data/electricity.db` is retained across container restarts through a bind mount.

## Tariff used

| Progressive slab | Rate |
| --- | ---: |
| First 50 units | ₹2.50 / unit |
| Next 100 units (51–150) | ₹4.50 / unit |
| Next 150 units (151–300) | ₹6.00 / unit |
| Above 300 units | ₹8.00 / unit |

Fixed charge is ₹50, duty is 5% of the energy charge, and other charges are ₹10. For example, 180 units results in ₹755 energy charge, ₹37.75 duty, and ₹852.75 total. The backend computes these values dynamically.

## Run with Docker Compose (recommended on Windows)

Install Docker Desktop and make sure its Linux container engine is running. Set up a local Basic Auth login first:

```powershell
Copy-Item .env.example .env
notepad .env
```

Set `APP_USERNAME` and `APP_PASSWORD` in `.env`, then run:

```powershell
docker compose up --build
```

Open [http://localhost:8080](http://localhost:8080). The SQLite database is stored in `data/electricity.db`; the `data` directory must be writable by Docker. Stop the service with `Ctrl+C`, or run `docker compose down`. The bind-mounted database remains in the project directory.

To rebuild after changing source files:

```powershell
docker compose up --build
```

## Build and run without Docker (Debian / Ubuntu / WSL)

Install the C++17 compiler, CMake, SQLite development headers, cpp-httplib, and nlohmann-json:

```bash
sudo apt-get update
sudo apt-get install -y build-essential cmake libsqlite3-dev libcpp-httplib-dev nlohmann-json3-dev
```

Build and run from the project root:

```bash
cmake -S backend -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
./build/electricity_server
```

The server listens on port `8080`, serves the frontend, and creates `data/electricity.db` on first run. Override its settings with environment variables:

```bash
PORT=8080 ELECTRICITY_DB=data/electricity.db FRONTEND_DIR=frontend ./build/electricity_server
```

Native runs leave Basic Auth disabled unless `REQUIRE_AUTH=true` and both `APP_USERNAME` and `APP_PASSWORD` are set. On Windows, Docker Compose is the simplest setup. Native compilation can also be done in WSL using the commands above.

## API overview

All calculation and validation endpoints are implemented in `backend/main.cpp`.

| Method | Endpoint | Purpose |
| --- | --- | --- |
| `GET` | `/api/health` | Backend health check |
| `GET` | `/api/tariff` | Read the active slab rates and fixed charges |
| `GET` | `/api/consumption?consumerId=...` | Retrieve saved readings |
| `POST` | `/api/consumption` | Validate, calculate, and save a reading |
| `DELETE` | `/api/consumption/{recordId}?consumerId=...` | Delete a reading |
| `GET` | `/api/analysis?consumerId=...` | Return record-backed summaries and chart data |
| `POST` | `/api/bills/calculate` | Calculate a bill without saving it |
| `POST` | `/api/bills` | Calculate and save a bill record |
| `GET` | `/api/bills?consumerId=...` | Retrieve saved bill history |
| `POST` | `/api/prediction` | Predict from saved history or manual units |

The consumer ID query parameter is optional; without one, endpoints return all locally stored records. When `REQUIRE_AUTH=true`, the server protects the frontend and API with one shared HTTP Basic Auth login. `/api/health` stays public for hosting-platform health checks. This is not per-consumer authentication: every authenticated user shares the same records.

Do not expose this demo with real customer data. Basic Auth protects the entire app with a shared login, but does not provide per-consumer authorization or production-grade account controls.

### Input rules

Consumer name, consumer ID, and meter number are required for consumption and bill forms. Units must be finite numeric values greater than or equal to zero and no greater than 1,000,000,000. A reading requires a `YYYY-MM` month, and the same consumer cannot save two readings for the same month; delete the existing record before re-entering it. Percentage change is `null` when previous-month usage is zero and is displayed as `N/A`.

## Project structure

```text
.
├── backend/
│   ├── CMakeLists.txt
│   └── main.cpp
├── data/
├── frontend/
│   ├── app.js
│   ├── index.html
│   └── styles.css
├── .dockerignore
├── .gitignore
├── docker-compose.yml
├── Dockerfile
└── README.md
```

## GitHub upload

Create an empty repository on GitHub, then replace the placeholder URL below with its HTTPS URL:

```bash
git init
git add .
git commit -m "Build smart electricity analysis system"
git branch -M main
git remote add origin https://github.com/<your-user>/<your-repository>.git
git push -u origin main
```

Database files and build output are excluded by `.gitignore`.

## Deployment

### Render

The project is prepared for a Render Docker Web Service, but this workspace cannot create or connect a Render account, push the source repository, or provision a live service. To publish it from your Render account:

1. Push the project to a GitHub repository you control, then create a Render **Web Service** connected to it and select the repository's `Dockerfile`.
2. Set `PORT=8080`, `ELECTRICITY_DB=/app/data/electricity.db`, `FRONTEND_DIR=/app/frontend`, and `REQUIRE_AUTH=true`.
3. In Render's environment settings, create `APP_USERNAME` and `APP_PASSWORD` values. Keep them out of source control and do not send them in chat.
4. Attach persistent writable storage mounted at `/app/data`; otherwise the SQLite database may be lost when a container is replaced. A persistent disk may incur hosting charges, so check the provider's current pricing before provisioning it.
5. Set the health-check path to `/api/health`, deploy, and use the `https://…onrender.com` URL shown in your Render dashboard.

The app must be deployed with its C++ backend; static-only hosting will not provide calculations or persistence. It uses one shared login, so do not store real consumer data in a public demo.

## Testing suggestions

- Save a reading with current 240 and previous 200 units: difference `40`, average `220`, percentage change `20%`.
- Save a reading with previous usage `0`: the percentage result should be `N/A`, not a divide-by-zero value.
- Calculate a bill for 180 units: energy `₹755`, duty `₹37.75`, total `₹852.75`.
- Try negative units and missing required details: the browser and API should reject them.
- Save at least two months for one consumer to enable the historical trend estimate and charts.
