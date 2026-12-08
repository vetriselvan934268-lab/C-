"use strict";

const $ = (selector, root = document) => root.querySelector(selector);
const $$ = (selector, root = document) => [...root.querySelectorAll(selector)];
const consumerStorageKey = "voltwise.consumerId";
const numberFormat = new Intl.NumberFormat("en-IN", { maximumFractionDigits: 2 });
const currencyFormat = new Intl.NumberFormat("en-IN", { minimumFractionDigits: 2, maximumFractionDigits: 2 });
const pageTitles = {
  dashboard: "Home dashboard",
  consumption: "Input & data management",
  bill: "Electricity bill calculator",
  analysis: "Consumption analysis",
  prediction: "Bill prediction",
  suggestions: "Energy-saving suggestions",
  history: "Bill history"
};
let pendingBillPayload = null;
let toastTimeout = null;
let lastAnalysis = null;

function esc(value) {
  return String(value ?? "").replace(/[&<>"']/g, character => ({
    "&": "&amp;",
    "<": "&lt;",
    ">": "&gt;",
    '"': "&quot;",
    "'": "&#39;"
  })[character]);
}

function units(value) {
  return `${numberFormat.format(Number(value) || 0)} kWh`;
}

function money(value) {
  return `₹${currencyFormat.format(Number(value) || 0)}`;
}

function signedUnits(value) {
  const amount = Number(value) || 0;
  return `${amount > 0 ? "+" : ""}${numberFormat.format(amount)} kWh`;
}

function percentage(value) {
  if (value === null || value === undefined) return "N/A";
  const amount = Number(value);
  return `${amount > 0 ? "+" : ""}${numberFormat.format(amount)}%`;
}

function monthLabel(value) {
  if (!value || !/^\d{4}-\d{2}$/.test(value)) return value || "—";
  const [year, month] = value.split("-").map(Number);
  return new Intl.DateTimeFormat("en", { month: "short", year: "numeric" }).format(new Date(year, month - 1, 1));
}

function showToast(message, isError = false) {
  const toast = $("#toast");
  toast.textContent = message;
  toast.classList.toggle("error-toast", isError);
  toast.classList.add("show");
  window.clearTimeout(toastTimeout);
  toastTimeout = window.setTimeout(() => toast.classList.remove("show"), 3600);
}

async function api(path, options = {}) {
  const response = await fetch(path, {
    ...options,
    headers: {
      ...(options.body ? { "Content-Type": "application/json" } : {}),
      ...(options.headers || {})
    }
  });
  let result;
  try {
    result = await response.json();
  } catch {
    throw new Error(`The server returned an unreadable response (${response.status}).`);
  }
  if (!response.ok) {
    throw new Error(result.error || `Request failed (${response.status}).`);
  }
  return result;
}

function consumerFilter() {
  const id = (localStorage.getItem(consumerStorageKey) || "").trim();
  return id ? `?consumerId=${encodeURIComponent(id)}` : "";
}

function rememberConsumerId(id) {
  const value = String(id || "").trim();
  if (!value) return;
  localStorage.setItem(consumerStorageKey, value);
  $$("#billForm [name=consumerId], #predictionConsumerId").forEach(input => {
    if (!input.value) input.value = value;
  });
}

function setFormStatus(selector, message, isError = false) {
  const element = $(selector);
  if (!element) return;
  element.textContent = message;
  element.classList.toggle("error", isError);
}

function setSubmitting(form, isSubmitting, buttonText) {
  const button = $("button[type=submit]", form);
  if (!button) return;
  button.disabled = isSubmitting;
  if (isSubmitting) {
    button.dataset.originalText = button.textContent;
    button.textContent = buttonText;
  } else if (button.dataset.originalText) {
    button.textContent = button.dataset.originalText;
    delete button.dataset.originalText;
  }
}

function navigate(view) {
  if (!pageTitles[view]) return;
  $$(".page").forEach(page => page.classList.toggle("active", page.dataset.page === view));
  $$(".nav-link").forEach(link => {
    const active = link.dataset.view === view;
    link.classList.toggle("active", active);
    if (active) link.setAttribute("aria-current", "page");
    else link.removeAttribute("aria-current");
  });
  $("#pageTitle").textContent = pageTitles[view];
  $("#sidebar").classList.remove("open");
  $("#menuToggle").setAttribute("aria-expanded", "false");

  const loaders = {
    dashboard: loadDashboard,
    consumption: loadConsumption,
    analysis: loadAnalysis,
    suggestions: loadSuggestions,
    history: loadBillHistory
  };
  if (loaders[view]) loaders[view]().catch(error => showToast(error.message, true));
}

function setEmptyRow(selector, columns, message) {
  $(selector).innerHTML = `<tr><td class="empty-cell" colspan="${columns}">${esc(message)}</td></tr>`;
}

function renderConsumption(records) {
  const rows = $("#consumptionRows");
  if (!records.length) {
    setEmptyRow("#consumptionRows", 9, "No saved readings match this consumer yet.");
    return;
  }
  rows.innerHTML = records.map((record, index) => `
    <tr>
      <td>${index + 1}</td>
      <td>${esc(monthLabel(record.month))}</td>
      <td>${esc(record.consumerId)}</td>
      <td>${units(record.currentUnits)}</td>
      <td>${units(record.previousUnits)}</td>
      <td>${signedUnits(record.difference)}</td>
      <td>${units(record.average)}</td>
      <td>${esc(record.createdAt)}</td>
      <td><button class="delete-button" type="button" data-delete-record="${Number(record.recordId)}" aria-label="Delete ${esc(monthLabel(record.month))} reading">Delete</button></td>
    </tr>`).join("");
}

async function loadConsumption() {
  const result = await api(`/api/consumption${consumerFilter()}`);
  renderConsumption(result.records || []);
}

function renderDashboard(analysis) {
  lastAnalysis = analysis;
  $("#dashboardScope").textContent = localStorage.getItem(consumerStorageKey) || "All consumers";
  $("#dashTotal").textContent = units(analysis.totalConsumption);
  $("#dashAverage").textContent = analysis.monthCount ? units(analysis.averageMonthlyConsumption) : "—";
  $("#dashCount").textContent = String(analysis.recordCount || 0);

  if (analysis.highestMonth) {
    $("#dashHighest").textContent = units(analysis.highestMonth.units);
    $("#dashHighestMonth").textContent = monthLabel(analysis.highestMonth.month);
  } else {
    $("#dashHighest").textContent = "—";
    $("#dashHighestMonth").textContent = "No recorded readings yet";
  }

  const records = analysis.records || [];
  if (!records.length) {
    setEmptyRow("#dashboardRecent", 4, "No readings saved yet. Add your first monthly reading.");
    return;
  }
  $("#dashboardRecent").innerHTML = records.slice(0, 5).map(record => `
    <tr>
      <td>${esc(monthLabel(record.month))}</td>
      <td>${esc(record.consumerId)}</td>
      <td>${units(record.currentUnits)}</td>
      <td>${signedUnits(record.difference)}</td>
    </tr>`).join("");
}

async function loadDashboard() {
  renderDashboard(await api(`/api/analysis${consumerFilter()}`));
}

function renderComparison(records) {
  if (!records.length) {
    setEmptyRow("#comparisonRows", 5, "No saved consumption data is available for comparison.");
    return;
  }
  $("#comparisonRows").innerHTML = records.map(record => {
    const change = record.percentageChange;
    const changeClass = change === null || change === undefined || Number(change) === 0
      ? ""
      : Number(change) > 0 ? "up" : "down";
    return `<tr>
      <td>${esc(monthLabel(record.month))}</td>
      <td>${units(record.currentUnits)}</td>
      <td>${units(record.previousUnits)}</td>
      <td>${signedUnits(record.difference)}</td>
      <td><span class="comparison-change ${changeClass}">${percentage(change)}</span></td>
    </tr>`;
  }).join("");
}

function drawBarChart(canvas, monthly) {
  const context = prepareCanvas(canvas);
  if (!context || !monthly.length) return;
  const { ctx, width, height } = context;
  const margin = { top: 16, right: 12, bottom: 42, left: 44 };
  const chartWidth = width - margin.left - margin.right;
  const chartHeight = height - margin.top - margin.bottom;
  const maxValue = niceMax(Math.max(...monthly.map(item => Number(item.units) || 0)));
  drawGrid(ctx, margin, chartWidth, chartHeight, maxValue);
  const slot = chartWidth / monthly.length;
  const barWidth = Math.min(42, slot * .58);

  monthly.forEach((item, index) => {
    const value = Number(item.units) || 0;
    const barHeight = chartHeight * value / maxValue;
    const x = margin.left + index * slot + (slot - barWidth) / 2;
    const y = margin.top + chartHeight - barHeight;
    const gradient = ctx.createLinearGradient(0, y, 0, margin.top + chartHeight);
    gradient.addColorStop(0, "#428de0");
    gradient.addColorStop(1, "#a9d0fa");
    roundedRect(ctx, x, y, barWidth, barHeight, 5, gradient);
    drawMonth(ctx, item.month, margin.left + index * slot + slot / 2, height - 12);
  });
}

function drawLineChart(canvas, monthly) {
  const context = prepareCanvas(canvas);
  if (!context || !monthly.length) return;
  const { ctx, width, height } = context;
  const margin = { top: 16, right: 16, bottom: 42, left: 44 };
  const chartWidth = width - margin.left - margin.right;
  const chartHeight = height - margin.top - margin.bottom;
  const maxValue = niceMax(Math.max(...monthly.map(item => Number(item.units) || 0)));
  drawGrid(ctx, margin, chartWidth, chartHeight, maxValue);
  const step = monthly.length > 1 ? chartWidth / (monthly.length - 1) : chartWidth;
  const points = monthly.map((item, index) => ({
    x: margin.left + (monthly.length > 1 ? index * step : chartWidth / 2),
    y: margin.top + chartHeight - chartHeight * (Number(item.units) || 0) / maxValue
  }));
  if (points.length > 1) {
    ctx.beginPath();
    points.forEach((point, index) => index ? ctx.lineTo(point.x, point.y) : ctx.moveTo(point.x, point.y));
    ctx.lineTo(points[points.length - 1].x, margin.top + chartHeight);
    ctx.lineTo(points[0].x, margin.top + chartHeight);
    ctx.closePath();
    const fill = ctx.createLinearGradient(0, margin.top, 0, margin.top + chartHeight);
    fill.addColorStop(0, "rgba(55, 137, 222, .20)");
    fill.addColorStop(1, "rgba(55, 137, 222, .015)");
    ctx.fillStyle = fill;
    ctx.fill();
    ctx.beginPath();
    points.forEach((point, index) => index ? ctx.lineTo(point.x, point.y) : ctx.moveTo(point.x, point.y));
    ctx.strokeStyle = "#347fce";
    ctx.lineWidth = 2.5;
    ctx.lineJoin = "round";
    ctx.stroke();
  }
  points.forEach((point, index) => {
    ctx.beginPath();
    ctx.arc(point.x, point.y, 4, 0, Math.PI * 2);
    ctx.fillStyle = "#fff";
    ctx.fill();
    ctx.strokeStyle = "#347fce";
    ctx.lineWidth = 2;
    ctx.stroke();
    const labelX = monthly.length === 1 ? width / 2 : point.x;
    drawMonth(ctx, monthly[index].month, labelX, height - 12);
  });
}

function prepareCanvas(canvas) {
  if (!canvas) return null;
  const rect = canvas.getBoundingClientRect();
  if (rect.width < 5) return null;
  const pixelRatio = window.devicePixelRatio || 1;
  canvas.width = Math.round(rect.width * pixelRatio);
  canvas.height = Math.round(rect.height * pixelRatio);
  const ctx = canvas.getContext("2d");
  ctx.scale(pixelRatio, pixelRatio);
  return { ctx, width: rect.width, height: rect.height };
}

function niceMax(value) {
  if (!Number.isFinite(value) || value <= 0) return 10;
  const magnitude = 10 ** Math.floor(Math.log10(value));
  return Math.ceil(value / magnitude * 1.18) * magnitude;
}

function drawGrid(ctx, margin, chartWidth, chartHeight, maxValue) {
  ctx.font = "10px Segoe UI, sans-serif";
  ctx.textAlign = "right";
  ctx.textBaseline = "middle";
  for (let index = 0; index <= 4; index += 1) {
    const y = margin.top + chartHeight * index / 4;
    const label = numberFormat.format(maxValue * (4 - index) / 4);
    ctx.fillStyle = "#96a2b3";
    ctx.fillText(label, margin.left - 8, y);
    ctx.beginPath();
    ctx.moveTo(margin.left, y);
    ctx.lineTo(margin.left + chartWidth, y);
    ctx.strokeStyle = "#edf1f6";
    ctx.lineWidth = 1;
    ctx.stroke();
  }
}

function drawMonth(ctx, value, x, y) {
  const [year, month] = String(value).split("-");
  const label = month && year ? new Intl.DateTimeFormat("en", { month: "short" }).format(new Date(Number(year), Number(month) - 1, 1)) : value;
  ctx.fillStyle = "#8794a6";
  ctx.font = "9px Segoe UI, sans-serif";
  ctx.textAlign = "center";
  ctx.textBaseline = "alphabetic";
  ctx.fillText(label, x, y);
}

function roundedRect(ctx, x, y, width, height, radius, fill) {
  if (height <= 0) return;
  const r = Math.min(radius, width / 2, height);
  ctx.beginPath();
  ctx.moveTo(x + r, y);
  ctx.arcTo(x + width, y, x + width, y + height, r);
  ctx.arcTo(x + width, y + height, x, y + height, r);
  ctx.arcTo(x, y + height, x, y, r);
  ctx.arcTo(x, y, x + width, y, r);
  ctx.closePath();
  ctx.fillStyle = fill;
  ctx.fill();
}

function renderAnalysis(analysis) {
  lastAnalysis = analysis;
  $("#analysisTotal").textContent = units(analysis.totalConsumption);
  $("#analysisAverage").textContent = analysis.monthCount ? units(analysis.averageMonthlyConsumption) : "—";
  $("#analysisHigh").textContent = analysis.highestMonth ? units(analysis.highestMonth.units) : "—";
  $("#analysisHighMonth").textContent = analysis.highestMonth ? monthLabel(analysis.highestMonth.month) : "No data";
  $("#analysisLow").textContent = analysis.lowestMonth ? units(analysis.lowestMonth.units) : "—";
  $("#analysisLowMonth").textContent = analysis.lowestMonth ? monthLabel(analysis.lowestMonth.month) : "No data";

  const monthly = analysis.monthly || [];
  const hasData = monthly.length > 0;
  const hasTrend = monthly.length > 1;
  $("#barChartEmpty").classList.toggle("hidden", hasData);
  $("#lineChartEmpty").classList.toggle("hidden", hasTrend);
  if (!hasData) {
    const canvas = $("#consumptionBarChart");
    canvas.getContext("2d").clearRect(0, 0, canvas.width, canvas.height);
  } else {
    drawBarChart($("#consumptionBarChart"), monthly);
  }
  if (hasTrend) {
    drawLineChart($("#consumptionLineChart"), monthly);
  } else {
    const canvas = $("#consumptionLineChart");
    canvas.getContext("2d").clearRect(0, 0, canvas.width, canvas.height);
  }
  renderComparison(analysis.records || []);
  renderUsageInsight(analysis);
}

async function loadAnalysis() {
  renderAnalysis(await api(`/api/analysis${consumerFilter()}`));
}

function renderUsageInsight(analysis) {
  const insight = $("#usageInsight");
  const records = analysis.records || [];
  if (records.length < 2) {
    insight.classList.add("hidden");
    return;
  }
  const latest = records[0];
  const change = latest.percentageChange;
  let message;
  if (change !== null && change !== undefined && Number(change) > 0) {
    message = `Your latest saved reading for ${monthLabel(latest.month)} is ${signedUnits(latest.difference)} compared with the previous month (${percentage(change)}). Review high-use appliances and consider the suggestions below.`;
  } else if (change !== null && change !== undefined && Number(change) < 0) {
    message = `Your latest saved reading for ${monthLabel(latest.month)} is ${signedUnits(latest.difference)} compared with the previous month (${percentage(change)}). Keep up the energy-saving habits that may have helped reduce usage.`;
  } else {
    message = `Your latest saved reading for ${monthLabel(latest.month)} is ${units(latest.currentUnits)}. Continue tracking monthly readings to spot changes early.`;
  }
  insight.innerHTML = `<strong>Based on your saved readings:</strong> ${esc(message)}`;
  insight.classList.remove("hidden");
}

async function loadSuggestions() {
  const analysis = await api(`/api/analysis${consumerFilter()}`);
  renderUsageInsight(analysis);
}

function billPayload(form) {
  const formData = new FormData(form);
  return {
    consumerName: String(formData.get("consumerName") || "").trim(),
    consumerId: String(formData.get("consumerId") || "").trim(),
    meterNumber: String(formData.get("meterNumber") || "").trim(),
    units: Number(formData.get("units"))
  };
}

function renderBill(result) {
  const bill = result.bill;
  $("#billPlaceholder").classList.add("hidden");
  $("#billResultContent").classList.remove("hidden");
  $("#billConsumerLabel").textContent = `${result.consumer.consumerName} · ${result.consumer.consumerId} · Meter ${result.consumer.meterNumber}`;
  $("#billTotal").textContent = money(bill.totalBill);
  $("#billUnitsLabel").textContent = units(bill.units);
  if (result.previousMonthUnits === null) {
    $("#billContext").textContent = "No saved consumption record is available for this Consumer ID.";
  } else {
    $("#billContext").textContent = `Previous saved usage: ${units(result.previousMonthUnits)} · Difference: ${signedUnits(result.consumptionDifference)} · Average: ${units(result.averageMonthlyUsage)}`;
  }

  $("#slabRows").innerHTML = bill.slabs.map(slab => `
    <tr><td>${esc(slab.range)}</td><td>${units(slab.units)}</td><td>${money(slab.rate)}</td><td>${money(slab.amount)}</td></tr>`).join("");
  $("#summaryEnergy").textContent = money(bill.energyCharge);
  $("#summaryFixed").textContent = money(bill.fixedCharge);
  $("#summaryDuty").textContent = money(bill.electricityDuty);
  $("#summaryOther").textContent = money(bill.otherCharges);
  $("#saveBill").disabled = false;
  setFormStatus("#saveBillStatus", "");
}

async function loadTariff() {
  const tariff = await api("/api/tariff");
  $("#slabRows").innerHTML = tariff.slabs.map(slab => `
    <tr><td>${esc(slab.range)}</td><td>—</td><td>${money(slab.rate)}</td><td>—</td></tr>`).join("");
  $("#summaryFixed").textContent = money(tariff.fixedCharge);
  $("#summaryDuty").textContent = `${numberFormat.format(tariff.electricityDutyPercent)}% of energy`;
  $("#summaryOther").textContent = money(tariff.otherCharges);
}

async function loadBillHistory() {
  const result = await api(`/api/bills${consumerFilter()}`);
  $("#billHistoryCount").textContent = `${result.bills.length} ${result.bills.length === 1 ? "bill" : "bills"}`;
  if (!result.bills.length) {
    setEmptyRow("#billHistoryRows", 7, "No bills saved yet. Calculate a bill and select Save bill history.");
    return;
  }
  $("#billHistoryRows").innerHTML = result.bills.map(bill => `
    <tr>
      <td>${esc(bill.createdAt)}</td>
      <td>${esc(bill.consumerName)}</td>
      <td>${esc(bill.consumerId)}</td>
      <td>${esc(bill.meterNumber)}</td>
      <td>${units(bill.units)}</td>
      <td>${money(bill.energyCharge)}</td>
      <td><strong>${money(bill.totalBill)}</strong></td>
    </tr>`).join("");
}

function localMonth() {
  const date = new Date();
  return `${date.getFullYear()}-${String(date.getMonth() + 1).padStart(2, "0")}`;
}

function startPrint() {
  document.body.classList.add("print-bill");
  const cleanup = () => document.body.classList.remove("print-bill");
  window.addEventListener("afterprint", cleanup, { once: true });
  window.print();
  window.setTimeout(cleanup, 1500);
}

function bindEvents() {
  document.addEventListener("click", event => {
    const navigation = event.target.closest("[data-view]");
    if (navigation) {
      event.preventDefault();
      navigate(navigation.dataset.view);
      return;
    }
    const deleteButton = event.target.closest("[data-delete-record]");
    if (deleteButton) {
      const recordId = Number(deleteButton.dataset.deleteRecord);
      if (!Number.isInteger(recordId) || !window.confirm("Delete this saved consumption record?")) return;
      const currentId = localStorage.getItem(consumerStorageKey);
      api(`/api/consumption/${recordId}${currentId ? `?consumerId=${encodeURIComponent(currentId)}` : ""}`, { method: "DELETE" })
        .then(async () => {
          showToast("Consumption record deleted.");
          await Promise.all([loadConsumption(), loadDashboard()]);
          if ($("#page-analysis").classList.contains("active")) await loadAnalysis();
        })
        .catch(error => showToast(error.message, true));
    }
  });

  $("#menuToggle").addEventListener("click", () => {
    const open = $("#sidebar").classList.toggle("open");
    $("#menuToggle").setAttribute("aria-expanded", String(open));
  });

  $("#consumptionForm").addEventListener("submit", async event => {
    event.preventDefault();
    const form = event.currentTarget;
    const data = Object.fromEntries(new FormData(form));
    data.consumerName = String(data.consumerName).trim();
    data.consumerId = String(data.consumerId).trim();
    data.meterNumber = String(data.meterNumber).trim();
    data.currentUnits = Number(data.currentUnits);
    data.previousUnits = Number(data.previousUnits);
    setSubmitting(form, true, "Calculating…");
    setFormStatus("#consumptionStatus", "");
    try {
      const result = await api("/api/consumption", { method: "POST", body: JSON.stringify(data) });
      rememberConsumerId(data.consumerId);
      $("#consumptionPlaceholder").classList.add("hidden");
      $("#consumptionResultContent").classList.remove("hidden");
      $("#resultMonth").textContent = `${monthLabel(result.record.month)} · Consumer ${result.record.consumerId}`;
      $("#resultCurrent").textContent = numberFormat.format(result.record.currentUnits);
      $("#resultPrevious").textContent = numberFormat.format(result.record.previousUnits);
      $("#resultDifference").textContent = signedUnits(result.record.difference);
      $("#resultAverage").textContent = numberFormat.format(result.record.average);
      $("#resultPercentage").textContent = percentage(result.record.percentageChange);
      setFormStatus("#consumptionStatus", "Saved successfully.");
      showToast(result.message);
      await Promise.all([loadConsumption(), loadDashboard()]);
      if ($("#page-analysis").classList.contains("active")) await loadAnalysis();
    } catch (error) {
      setFormStatus("#consumptionStatus", error.message, true);
      showToast(error.message, true);
    } finally {
      setSubmitting(form, false);
    }
  });

  $("#billForm").addEventListener("submit", async event => {
    event.preventDefault();
    const form = event.currentTarget;
    const payload = billPayload(form);
    pendingBillPayload = payload;
    setSubmitting(form, true, "Calculating…");
    setFormStatus("#billStatus", "");
    $("#saveBill").disabled = true;
    try {
      const result = await api("/api/bills/calculate", { method: "POST", body: JSON.stringify(payload) });
      rememberConsumerId(payload.consumerId);
      renderBill(result);
      setFormStatus("#billStatus", "Calculation complete.");
      showToast("Bill calculated by the C++ backend.");
    } catch (error) {
      setFormStatus("#billStatus", error.message, true);
      showToast(error.message, true);
    } finally {
      setSubmitting(form, false);
    }
  });

  $("#billForm").addEventListener("input", () => {
    if (!pendingBillPayload) return;
    pendingBillPayload = null;
    $("#billResultContent").classList.add("hidden");
    $("#billPlaceholder").classList.remove("hidden");
    $("#saveBill").disabled = true;
    setFormStatus("#billStatus", "Details changed. Recalculate the bill before saving.");
    setFormStatus("#saveBillStatus", "");
  });

  $("#saveBill").addEventListener("click", async () => {
    if (!pendingBillPayload) return;
    const button = $("#saveBill");
    button.disabled = true;
    setFormStatus("#saveBillStatus", "Saving bill history…");
    try {
      const result = await api("/api/bills", { method: "POST", body: JSON.stringify(pendingBillPayload) });
      setFormStatus("#saveBillStatus", result.message);
      showToast(result.message);
      await loadBillHistory();
    } catch (error) {
      button.disabled = false;
      setFormStatus("#saveBillStatus", error.message, true);
      showToast(error.message, true);
    }
  });

  $("#downloadBill").addEventListener("click", startPrint);
  $("#printBill").addEventListener("click", startPrint);
  $("#refreshConsumption").addEventListener("click", () => loadConsumption().catch(error => showToast(error.message, true)));
  $("#refreshAnalysis").addEventListener("click", () => loadAnalysis().catch(error => showToast(error.message, true)));
  $("#refreshBills").addEventListener("click", () => loadBillHistory().catch(error => showToast(error.message, true)));

  $("#predictionForm").addEventListener("submit", async event => {
    event.preventDefault();
    const form = event.currentTarget;
    const formData = new FormData(form);
    const consumerId = String(formData.get("consumerId") || "").trim();
    const enteredUnits = String(formData.get("units") || "").trim();
    const payload = {};
    if (consumerId) payload.consumerId = consumerId;
    if (enteredUnits !== "") payload.units = Number(enteredUnits);
    setSubmitting(form, true, "Estimating…");
    setFormStatus("#predictionStatus", "");
    try {
      const result = await api("/api/prediction", { method: "POST", body: JSON.stringify(payload) });
      if (consumerId) rememberConsumerId(consumerId);
      $("#predictionPlaceholder").classList.add("hidden");
      $("#predictionResultContent").classList.remove("hidden");
      $("#predictedTotal").textContent = money(result.bill.totalBill);
      $("#predictedUnits").textContent = `${units(result.predictedUnits)} predicted`;
      const methodNote = result.historicalMonthsUsed
        ? `${result.predictionMethod} · ${result.historicalMonthsUsed} saved month${result.historicalMonthsUsed === 1 ? "" : "s"} used`
        : result.predictionMethod;
      $("#predictionMethod").textContent = methodNote;
      $("#predictionBreakdown").innerHTML = `
        <div class="estimate-row"><span>Estimated energy charge</span><strong>${money(result.bill.energyCharge)}</strong></div>
        <div class="estimate-row"><span>Estimated fixed charge</span><strong>${money(result.bill.fixedCharge)}</strong></div>
        <div class="estimate-row"><span>Estimated electricity duty (5%)</span><strong>${money(result.bill.electricityDuty)}</strong></div>
        <div class="estimate-row"><span>Estimated other charges</span><strong>${money(result.bill.otherCharges)}</strong></div>`;
      setFormStatus("#predictionStatus", "Estimate ready.");
    } catch (error) {
      setFormStatus("#predictionStatus", error.message, true);
      showToast(error.message, true);
    } finally {
      setSubmitting(form, false);
    }
  });
}

async function init() {
  $("#consumptionMonth").value = localMonth();
  const savedId = localStorage.getItem(consumerStorageKey) || "";
  $$("#consumptionForm [name=consumerId], #billForm [name=consumerId], #predictionConsumerId").forEach(input => {
    input.value = savedId;
  });

  bindEvents();
  try {
    await api("/api/health");
    $(".topbar-status span:last-child").textContent = "Backend ready";
    await Promise.all([loadDashboard(), loadConsumption(), loadTariff()]);
  } catch (error) {
    $(".topbar-status span:last-child").textContent = "Backend unavailable";
    $(".topbar-status").classList.add("backend-error");
    showToast(`Could not connect to the C++ backend: ${error.message}`, true);
  }
}

window.addEventListener("resize", () => {
  if ($("#page-analysis").classList.contains("active") && lastAnalysis) renderAnalysis(lastAnalysis);
});

init();
