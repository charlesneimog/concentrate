import { connectLive } from "./live.js";
import * as Utils from "../utils/helpers.js";
import * as API from "../api/client.js";

export class StateManager {
    constructor(app) {
        this.app = app;

        // Expose utils on the app instance so existing method bodies
        // can keep calling `this.escapeHtml(...)`, etc.
        Object.assign(app, Utils);

        const methods = [
            // view + lifecycle
            "setView",
            "isPageActive",
            "refreshStatsOnly",
            "refreshAll",
            "handleKeyDown",
            "initHistoryFilters",
            "setupEventListeners",
            "startLiveUpdates",
            "applyLiveSnapshot",
            "refreshTaskDetail",
            "updateAppVersion",
            "init",

            // settings/monitoring
            "setMonitoringEnabled",
            "loadEvents",
            "loadHistory",

            // focus/task state
            "setCurrentTaskId",
            "showCurrentTask",
            "syncCurrentTask",

            // status rendering
            "renderCurrentStatus",
            "updateFocusWarning",

            // timer + audio
            "setActivityIndicator",
            "ensureAudioContext",
            "playTimerEndSound",
            "parseDurationInput",
            "updateTimerDisplay",
            "stopTimer",
            "startTimer",

            // duration modal
            "openDurationModal",
            "closeDurationModal",
            "saveDurationModal",
        ];

        methods.forEach((name) => {
            app[name] = this[name].bind(app);
        });

        // Bind handlers (same behavior as before)
        app.refreshAll = app.refreshAll.bind(app);
        app.setView = app.setView.bind(app);
        app.handleKeyDown = app.handleKeyDown.bind(app);

        app.startTimer = app.startTimer.bind(app);
        app.stopTimer = app.stopTimer.bind(app);
        app.openDurationModal = app.openDurationModal.bind(app);
        app.closeDurationModal = app.closeDurationModal.bind(app);
        app.saveDurationModal = app.saveDurationModal.bind(app);
    }

    // ==================== VIEW MANAGEMENT ====================
    setView(view) {
        this.currentView = view;
        this._assistant.setView(view);
        this._agenda.setVisible(view === "agenda");
        if (view !== "behavior") this._behavior.hide();

        const tasksView = document.getElementById("view-tasks");
        const historyView = document.getElementById("view-history");
        const behaviorView = document.getElementById("view-behavior");
        if (behaviorView) behaviorView.classList.toggle("hidden", view !== "behavior");
        const pomodoroView = document.getElementById("view-pomodoro");

        const tasksAside = document.getElementById("tasks-aside");
        const historyAside = document.getElementById("history-aside");

        if (tasksView) tasksView.classList.toggle("hidden", view !== "tasks");
        if (historyView) historyView.classList.toggle("hidden", view !== "history");
        if (pomodoroView) pomodoroView.classList.toggle("hidden", view !== "pomodoro");

        if (tasksAside) {
            tasksAside.classList.toggle("lg:flex", view === "tasks");
        }
        if (historyAside) {
            historyAside.classList.toggle("lg:flex", view === "history");
        }

        document.querySelectorAll(".nav-link[data-view]").forEach((link) => {
            const isActive = link.dataset.view === view;
            if (isActive) link.setAttribute("aria-current", "page");
            else link.removeAttribute("aria-current");

            link.classList.remove(
                "bg-primary/10",
                "dark:bg-primary-dark/10",
                "text-primary",
                "dark:text-primary-dark",
                "font-semibold",
                "text-gray-500",
                "dark:text-gray-400",
                "hover:bg-gray-50",
                "dark:hover:bg-gray-700",
                "hover:text-gray-900",
                "dark:hover:text-white",
                "hover:bg-primary/20",
                "dark:hover:bg-primary-dark/20",
                "hover:text-primary",
                "dark:hover:text-primary-dark",
            );

            if (isActive) {
                link.classList.add(
                    "bg-primary/10",
                    "dark:bg-primary-dark/10",
                    "text-primary",
                    "dark:text-primary-dark",
                    "font-semibold",
                    "hover:bg-primary/20",
                    "dark:hover:bg-primary-dark/20",
                    "hover:text-primary",
                    "dark:hover:text-primary-dark",
                );
            } else {
                link.classList.add(
                    "text-gray-500",
                    "dark:text-gray-400",
                    "hover:bg-gray-50",
                    "dark:hover:bg-gray-700",
                    "hover:text-gray-900",
                    "dark:hover:text-white",
                );
            }
        });

        if (view === "assistant") {
            this.refreshStatsOnly();
        } else if (view === "tasks") {
            if (!this.tasksLoaded) this.refreshAll();
            else {
                this.refreshStatsOnly();
                this.refreshTaskDetail().catch(console.error);
            }
        } else if (view === "behavior") {
            this._behavior.show();
        } else if (view === "history") {
            this.renderHistory();
        } else if (view === "pomodoro") {
            this.updatePomodoroDisplay();
            this.restorePomodoroFromServer();
            this.refreshPomodoroTodayStats();
        }

        let pageTitle = "Focus Dashboard";
        if (view === "tasks") pageTitle = "Concentrate · Focus & Chat";
        else if (view === "pomodoro") pageTitle = "Focus Dashboard - Pomodoro";
        else if (view === "behavior") pageTitle = "Focus Dashboard - Behavior";
        else if (view === "agenda") pageTitle = "Concentrate · Agenda";
        else if (view === "assistant") pageTitle = "Concentrate · AI Chat";
        else if (view === "history") pageTitle = "Focus Dashboard - History";

        document.title = pageTitle;
    }

    isPageActive() {
        return document.visibilityState === "visible" && document.hasFocus();
    }

    // ==================== CORE REFRESH ====================
    async refreshStatsOnly() {
        if (document.hidden) return;
        if (this.statsPending) return this.statsPending;

        this.statsPending = API.loadDashboard().then((data) => {
            if (!data || document.hidden) return;
            const updates = [
                this.updateHydrationSummary(data.hydration),
                this.updateMonitoringSummary(data.monitoring),
            ];
            if (this.currentView === "tasks") {
                updates.push(this.updateDailyFocus(data.focus),
                    this.updateDailyActivities(data.recurring, data.daily),
                    this.updateTasksCategories(data.categories));
            }
            return Promise.allSettled(updates);
        }).catch(console.error).finally(() => { this.statsPending = null; });
        return this.statsPending;
    }

    async refreshAll({ syncTasks = false } = {}) {
        if (!syncTasks && this.currentView === "history") {
            await this.renderHistory();
            return;
        }
        if (!syncTasks && this.currentView !== "tasks") return;
        if (this.tasksPending) {
            if (!syncTasks) return this.tasksPending;
            await this.tasksPending;
        }

        this.tasksPending = (async () => {
            const stats = this.refreshStatsOnly();
            const tasks = await this.loadTasks();
            if (!this.anytypeError) this.lastTasks = tasks;
            this.tasksLoaded = !this.anytypeError;
            this.renderTasks(this.lastTasks);
            this.renderCurrentTask(this.lastTasks);
            this.updateAnytypeWarning();
            Promise.allSettled([this.refreshTaskDetail(), stats]);
            return { count: tasks.length, error: this.anytypeError };
        })().finally(() => { this.tasksPending = null; });
        return this.tasksPending;
    }

    async setMonitoringEnabled(enabled, privacyPause) {
        await API.setMonitoringEnabled(enabled, privacyPause);
    }

    async loadEvents() {
        return await API.loadEvents();
    }

    async loadHistory() {
        return await API.loadHistoryRaw();
    }

    showCurrentTask(id) {
        if (this.currentTaskId === id) return;
        this.currentTaskId = id;
        this.taskDetailVersion = null;
        this.renderCurrentTask(this.lastTasks);
    }

    syncCurrentTask() {
        // The POST and live stream can arrive in either order.
        if (this.taskAck && this.liveSnapshot?.task_version >= this.taskAck.version) this.taskAck = null;
        if (this.taskSaving) return;
        this.showCurrentTask(this.taskAck ? this.taskAck.id : this.liveSnapshot?.task_id || null);
    }

    async setCurrentTaskId(taskId) {
        this.showCurrentTask(taskId);
        if (this.taskSaving) return;

        // Serialize writes and skip intermediate selections during rapid clicks.
        this.taskSaving = true;
        this.taskSelectionError = null;
        this.updateAnytypeWarning();
        try {
            let id;
            do {
                id = this.currentTaskId;
                try {
                    const result = await API.setCurrentTaskOnServer(id || "");
                    this.taskAck = { id, version: result.task_version };
                } catch (error) {
                    if (this.currentTaskId === id) this.taskSelectionError = error.message;
                }
            } while (this.currentTaskId !== id);
        } finally {
            this.taskSaving = false;
            this.syncCurrentTask();
            this.updateAnytypeWarning();
            this.refreshTaskDetail().catch(console.error);
        }
    }

    async refreshTaskDetail() {
        const id = this.currentTaskId;
        const version = this.liveSnapshot?.task_version;
        if (version == null || this.liveSnapshot.task_id !== id || this.liveSnapshot.task_ready === false) return;
        if (!id || this.taskDetailVersion === version || this.currentView !== "tasks") return;
        if (this.taskDetailPending === version) return;
        this.taskDetailPending = version;
        try {
            const detail = await API.loadAnytypeTask(id);
            if (detail?.id !== id || this.currentTaskId !== id || this.liveSnapshot?.task_version !== version) return;
            this.taskDetailVersion = version;
            const index = this.lastTasks.findIndex((task) => String(task.id) === id);
            const previous = this.lastTasks[index];
            const task = { ...previous, ...detail,
                category: previous?.category ?? detail.category ?? null,
                priority: previous?.priority ?? detail.priority ?? null };
            if (previous) this.lastTasks[index] = task;
            else this.lastTasks.push(task);
            // Most detail responses only add markdown to an existing row.
            if (!previous || ["title", "done", "category", "priority", "allowed_app_ids", "allowed_titles"]
                .some((key) => JSON.stringify(previous[key]) !== JSON.stringify(task[key]))) {
                this.renderTasks(this.lastTasks);
            }
            this.renderCurrentTask(this.lastTasks);
        } finally {
            if (this.taskDetailPending === version) this.taskDetailPending = null;
        }
    }

    // ==================== STATUS RENDERING ====================
    renderCurrentStatus(current) {
        const status = document.getElementById("current-status");
        if (!status) return;
        const statusText = document.getElementById("current-status-text");

        const activeDot = document.getElementById("activity-indicator-active");
        const idleDot = document.getElementById("activity-indicator-idle");

        if (!this.monitoringEnabled) {
            if (statusText) {
                statusText.textContent = "Not Monitoring Activities";
            } else {
                status.textContent = "Not Monitoring Activities";
            }
            if (activeDot) activeDot.classList.toggle("hidden", true);
            if (idleDot) idleDot.classList.toggle("hidden", false);
            return;
        }

        if (!current) {
            const messages = { no_window: "No focused window", inactive: "Inactive", locked: "Screen locked",
                suspended: "Suspended", break: "Pomodoro break", ipc_unavailable: "Window information unavailable" };
            const label = messages[this.liveSnapshot?.behavior?.status] || "Waiting for activity";
            if (statusText) {
                statusText.textContent = label;
            } else {
                status.textContent = label;
            }
            if (activeDot) activeDot.classList.toggle("hidden", true);
            if (idleDot) idleDot.classList.toggle("hidden", false);
            return;
        }

        if (activeDot) activeDot.classList.toggle("hidden", false);
        if (idleDot) idleDot.classList.toggle("hidden", true);
        const app = current.app_id || "(unknown)";
        const title = current.title || "(untitled)";
        if (statusText) {
            statusText.textContent = `${app} — ${title}`;
        } else {
            status.textContent = `${app} — ${title}`;
        }
    }

    updateFocusWarning(current) {
        const warning = document.getElementById("focus-warning");
        if (!warning) return;
        const labels = { 1: "Task aligned", 2: "Away from task", 5: "Uncertain" };
        const state = current?.focus_state;
        const label = labels[state] || "";
        const classes = {
            1: "bg-emerald-100 text-emerald-700 dark:bg-emerald-900/40 dark:text-emerald-300",
            2: "bg-red-100 text-red-700 dark:bg-red-900/40 dark:text-red-300",
            5: "bg-gray-100 text-gray-700 dark:bg-gray-700 dark:text-gray-200",
        };
        warning.textContent = label;
        warning.className = label ? "inline-flex items-center rounded-full px-2 py-0.5 text-xs font-semibold mr-2 " + classes[state] : "hidden";
        this.amIFocused = state === 1;
    }

    // ==================== TIMER METHODS ====================
    setActivityIndicator(isActive) {
        const activeDot = document.getElementById("activity-indicator-active");
        const idleDot = document.getElementById("activity-indicator-idle");
        if (activeDot) activeDot.classList.toggle("hidden", !isActive);
        if (idleDot) idleDot.classList.toggle("hidden", isActive);
    }

    ensureAudioContext() {
        if (!this.audioContext) {
            const Ctx = window.AudioContext || window.webkitAudioContext;
            if (!Ctx) return null;
            this.audioContext = new Ctx();
        }
        if (this.audioContext.state === "suspended") {
            this.audioContext.resume().catch(() => {});
        }
        return this.audioContext;
    }

    playTimerEndSound() {
        const ctx = this.ensureAudioContext();
        if (!ctx) return;

        const now = ctx.currentTime;
        const duration = 0.9;

        const oscillator = ctx.createOscillator();
        const gain = ctx.createGain();
        const compressor = ctx.createDynamicsCompressor();

        oscillator.type = "sine";
        oscillator.frequency.setValueAtTime(880, now);

        gain.gain.setValueAtTime(0.0001, now);
        gain.gain.exponentialRampToValueAtTime(1.2, now + 0.02);
        gain.gain.exponentialRampToValueAtTime(0.0001, now + duration);

        compressor.threshold.setValueAtTime(-24, now);
        compressor.knee.setValueAtTime(30, now);
        compressor.ratio.setValueAtTime(12, now);
        compressor.attack.setValueAtTime(0.003, now);
        compressor.release.setValueAtTime(0.25, now);

        oscillator.connect(gain);
        gain.connect(compressor);
        compressor.connect(ctx.destination);

        oscillator.start(now);
        oscillator.stop(now + duration);
    }

    parseDurationInput(value) {
        const v = String(value || "")
            .trim()
            .toLowerCase();
        if (!v) return 0;
        const match = v.match(/(\d+(?:\.\d+)?)([hms])?/);
        if (!match) return 0;
        const num = parseFloat(match[1]);
        const unit = match[2] || "m";
        if (unit === "h") return Math.round(num * 3600);
        if (unit === "s") return Math.round(num);
        return Math.round(num * 60);
    }

    updateTimerDisplay(seconds) {
        const hrs = document.getElementById("timer-hrs");
        const min = document.getElementById("timer-min");
        const sec = document.getElementById("timer-sec");
        const h = Math.floor(seconds / 3600);
        const m = Math.floor((seconds % 3600) / 60);
        const s = Math.floor(seconds % 60);
        if (hrs) hrs.textContent = String(h).padStart(2, "0");
        if (min) min.textContent = String(m).padStart(2, "0");
        if (sec) sec.textContent = String(s).padStart(2, "0");
    }

    stopTimer() {
        this.timerRunning = false;
        if (this.timerInterval) {
            clearInterval(this.timerInterval);
            this.timerInterval = null;
        }
        this.setActivityIndicator(false);
        const button = document.getElementById("record-toggle");
        if (button) {
            const icon = button.querySelector(".material-symbols-outlined");
            const label = button.querySelector("span:not(.material-symbols-outlined)");
            if (icon) icon.textContent = "play_arrow";
            if (label) label.textContent = "Start Focus";
        }
    }

    startTimer(seconds) {
        this.timerSeconds = Math.max(0, seconds);
        this.updateTimerDisplay(this.timerSeconds);
        this.stopTimer();
        if (this.timerSeconds <= 0) return;
        this.timerRunning = true;
        this.setActivityIndicator(true);
        const button = document.getElementById("record-toggle");
        if (button) {
            const icon = button.querySelector(".material-symbols-outlined");
            const label = button.querySelector("span:not(.material-symbols-outlined)");
            if (icon) icon.textContent = "pause";
            if (label) label.textContent = "Pause";
        }
        this.timerInterval = setInterval(() => {
            if (!this.amIFocused) return;
            if (!this.timerRunning) return;
            this.timerSeconds = Math.max(0, this.timerSeconds - 1);
            this.updateTimerDisplay(this.timerSeconds);
            if (this.timerSeconds <= 0) {
                this.playTimerEndSound();
                this.stopTimer();
                const status = document.getElementById("current-status");
                if (status) status.textContent = "Time's up";
            }
        }, 1000);
    }

    // ==================== DURATION MODAL ====================
    openDurationModal() {
        const modal = document.getElementById("duration-modal");
        const input = document.getElementById("duration-modal-input");
        if (input) input.value = this.currentDurationValue || "25m";
        if (modal) {
            modal.classList.remove("hidden");
            modal.classList.add("flex");
            modal.setAttribute("aria-hidden", "false");
        }
        setTimeout(() => input?.focus(), 0);
    }

    closeDurationModal() {
        const modal = document.getElementById("duration-modal");
        if (modal) {
            modal.classList.add("hidden");
            modal.classList.remove("flex");
            modal.setAttribute("aria-hidden", "true");
        }
    }

    saveDurationModal() {
        const input = document.getElementById("duration-modal-input");
        const value = input?.value || "";
        this.currentDurationValue = value || "25m";
        if (!this.timerRunning) {
            const seconds = this.parseDurationInput(this.currentDurationValue);
            this.updateTimerDisplay(seconds);
        }
        this.closeDurationModal();
    }

    // ==================== EVENT HANDLERS ====================
    handleKeyDown(event) {
        if (event.key === "Enter") {
            event.preventDefault();
            this.submitTask();
        }
    }

    initHistoryFilters() {
        // Delegated to HistoryManager if present
        if (typeof this.historyManagerInitHistoryFilters === "function") {
            return this.historyManagerInitHistoryFilters();
        }
        if (
            typeof this.initHistoryFilters === "function" &&
            this.initHistoryFilters !== StateManager.prototype.initHistoryFilters
        ) {
            // already attached by history module
            return this.initHistoryFilters();
        }

        // fallback: keep same defaults
        this.historyDays = 30;
    }

    // ==================== INITIALIZATION ====================
    setupEventListeners() {
        document.getElementById("task-submit")?.addEventListener("click", this.submitTask);
        document.getElementById("task-name")?.addEventListener("keydown", this.handleKeyDown);

        document.getElementById("tasks-container")?.addEventListener("click", async (event) => {
            const button = event.target.closest("button[data-task-id]");
            if (!button) return;

            event.stopPropagation();
            const taskId = button.dataset.taskId;
            if (!taskId) return;

            const task = Array.isArray(this.lastTasks)
                ? this.lastTasks.find((t) => String(t.id) === String(taskId))
                : null;

            if (!task) return;

            await this.setCurrentTaskId(this.currentTaskId === taskId ? null : taskId);
        });

        document.querySelectorAll(".nav-link[data-view]").forEach((link) => {
            link.addEventListener("click", (event) => {
                event.preventDefault();
                const view = link.dataset.view || "tasks";
                this.setView(view);
                if (view === "assistant") this._assistant.showChat();
            });
        });

        document.getElementById("history-export")?.addEventListener("click", async () => {
            if (typeof this.exportHistory === "function") {
                return this.exportHistory();
            }
            const history = await this.loadHistory();
            const blob = new Blob([JSON.stringify(history || [], null, 2)], { type: "application/json" });
            const url = URL.createObjectURL(blob);
            const link = document.createElement("a");
            link.href = url;
            link.download = "focus-history.json";
            document.body.appendChild(link);
            link.click();
            link.remove();
            URL.revokeObjectURL(url);
        });

        document.getElementById("duration-modal-close")?.addEventListener("click", this.closeDurationModal);
        document.getElementById("duration-modal-cancel")?.addEventListener("click", this.closeDurationModal);
        document.getElementById("duration-modal-save")?.addEventListener("click", this.saveDurationModal);

        document.getElementById("duration-modal")?.addEventListener("click", (event) => {
            if (event.target.id === "duration-modal") this.closeDurationModal();
        });

        document.getElementById("duration-modal-input")?.addEventListener("keydown", (event) => {
            if (event.key === "Enter") {
                event.preventDefault();
                this.saveDurationModal();
            }
            if (event.key === "Escape") {
                event.preventDefault();
                this.closeDurationModal();
            }
        });

        document.getElementById("anytype-config-open")?.addEventListener("click", this.openAnytypeConfigModal);
        const anytypeConfigButton = document.querySelector("button[data-anytype-config='open']");
        if (anytypeConfigButton && !document.getElementById("anytype-config-open")) {
            anytypeConfigButton.addEventListener("click", this.openAnytypeConfigModal);
        }

        document.getElementById("anytype-config-close")?.addEventListener("click", this.closeAnytypeConfigModal);
        document.getElementById("anytype-config-cancel")?.addEventListener("click", this.closeAnytypeConfigModal);
        document.getElementById("anytype-refresh-open")?.addEventListener("click", this.refreshAnytypeCache);
        document.getElementById("anytype-config-save")?.addEventListener("click", this.saveAnytypeConfig);
        document.getElementById("anytype-auth-challenge")?.addEventListener("click", this.createAnytypeChallenge);
        document.getElementById("anytype-auth-create")?.addEventListener("click", this.createAnytypeApiKey);
        document.getElementById("anytype-spaces-refresh")?.addEventListener("click", this.loadAnytypeSpaces);
        document.getElementById("anytype-space-save")?.addEventListener("click", this.saveAnytypeSpace);

        document.getElementById("anytype-config-modal")?.addEventListener("click", (event) => {
            if (event.target.id === "anytype-config-modal") this.closeAnytypeConfigModal();
        });

        this.initHistoryFilters();

        const anytypeSpaceIdInput = document.getElementById("anytype-space-id");
        if (anytypeSpaceIdInput) {
            anytypeSpaceIdInput.addEventListener("keydown", (event) => {
                if (event.key === "Enter") {
                    event.preventDefault();
                    this.saveAnytypeConfig();
                }
                if (event.key === "Escape") {
                    event.preventDefault();
                    this.closeAnytypeConfigModal();
                }
            });
        }

        const anytypeApiKeyInput = document.getElementById("anytype-api-key");
        if (anytypeApiKeyInput) {
            anytypeApiKeyInput.addEventListener("keydown", (event) => {
                if (event.key === "Enter") {
                    event.preventDefault();
                    this.saveAnytypeConfig();
                }
                if (event.key === "Escape") {
                    event.preventDefault();
                    this.closeAnytypeConfigModal();
                }
            });
        }

        document.querySelectorAll(".duration-preset").forEach((btn) => {
            btn.addEventListener("click", () => {
                const value = btn.getAttribute("data-value") || "";
                const input = document.getElementById("duration-modal-input");
                if (input) input.value = value;
            });
        });

        document.getElementById("monitoring-toggle")?.addEventListener("change", async (event) => {
            try {
                await this.setMonitoringEnabled(event.target.checked);
            } catch (error) {
                event.target.checked = this.monitoringEnabled;
                console.error(error);
            }
        });

        const openBtn = document.getElementById("daily-config-open");
        const modal = document.getElementById("daily-config-modal");
        const closeBtn = document.getElementById("daily-config-close");
        const saveBtn = document.getElementById("daily-config-save");
        const cancelBtn = document.getElementById("daily-config-cancel");

        if (openBtn && modal) {
            openBtn.onclick = () => {
                const nameEl = document.getElementById("daily-name");
                const appIdsEl = document.getElementById("daily-appids");
                const appTitlesEl = document.getElementById("daily-apptitles");
                const iconEl = document.getElementById("daily-icon");
                const colorEl = document.getElementById("daily-color");

                if (nameEl) nameEl.value = "";
                if (appIdsEl) appIdsEl.value = "";
                if (appTitlesEl) appTitlesEl.value = "";
                if (iconEl) iconEl.value = "";
                if (colorEl) colorEl.value = "";

                modal.classList.remove("hidden");
            };
        }

        if (closeBtn && modal) closeBtn.onclick = () => modal.classList.add("hidden");
        if (cancelBtn && modal) cancelBtn.onclick = () => modal.classList.add("hidden");

        if (saveBtn && modal) {
            saveBtn.onclick = async () => {
                const data = {
                    name: document.getElementById("daily-name").value.trim(),
                    appIds: document
                        .getElementById("daily-appids")
                        .value.split(";")
                        .map((s) => s.trim())
                        .filter(Boolean),
                    appTitles: document
                        .getElementById("daily-apptitles")
                        .value.split(";")
                        .map((s) => s.trim())
                        .filter(Boolean),
                    icon: document.getElementById("daily-icon").value.trim(),
                    color: document.getElementById("daily-color").value,
                };

                await API.saveRecurringTask(data);
                modal.classList.add("hidden");
            };
        }
    }

    startLiveUpdates() {
        connectLive(this.applyLiveSnapshot, (connected) => this._behavior.setConnected(connected));
    }

    applyLiveSnapshot(snapshot) {
        if (!snapshot?.behavior) return;
        const old = this.liveSnapshot;
        this.liveSnapshot = snapshot;
        this.monitoringEnabled = snapshot.monitoring_enabled;
        const toggle = document.getElementById("monitoring-toggle");
        if (toggle) {
            toggle.checked = this.monitoringEnabled;
            toggle.disabled = snapshot.monitoring_mode === "privacy_pause";
        }
        const current = snapshot.current?.app_id || snapshot.current?.title ? snapshot.current : null;
        if (!old || old.monitoring_mode !== snapshot.monitoring_mode ||
            old.behavior?.status !== snapshot.behavior.status ||
            JSON.stringify(old.current) !== JSON.stringify(snapshot.current)) {
            this.lastCurrentFocus = current;
            this.renderCurrentStatus(current);
            this.updateFocusWarning(current);
        }
        this.syncCurrentTask();
        if (old?.task_error !== snapshot.task_error) this.updateAnytypeWarning();
        if (old?.task_version !== snapshot.task_version) this.refreshTaskDetail().catch(console.error);
        if (old?.data_version !== snapshot.data_version && !this.statsTimer &&
            (this.currentView === "tasks" || this.currentView === "assistant") && !this.tasksPending) {
            // Coalesce bursts of short activity intervals before refreshing the historical totals.
            this.statsTimer = setTimeout(() => {
                this.statsTimer = null;
                this.refreshStatsOnly();
            }, old ? 5000 : 250);
        }
        if (old && old.pomodoro_version !== snapshot.pomodoro_version && this.currentView === "pomodoro") {
            Promise.resolve(this.pomodoro.pendingSave).catch(() => {}).then(() => this.restorePomodoroFromServer());
            this.refreshPomodoroTodayStats();
        }
        this._behavior.update(snapshot, old);
    }

    async updateAppVersion() {
        const el = document.getElementById("concentrate-version");
        if (!el) return;

        try {
            const result = await API.loadVersion();
            if (result?.ok && result.version) {
                el.textContent = result.version;
            }
        } catch {
            // Ignore version fetch failures (UI stays blank)
        }
    }

    init() {
        this.setActivityIndicator(true);

        this.updateAppVersion();

        this.setupEventListeners();

        this.setupTokenInput(document.getElementById("meetingAppIds"));
        this.setupTokenInput(document.getElementById("meetingAppTitles"));
        this.setupTokenInput(document.getElementById("noteAppIds"));
        this.setupTokenInput(document.getElementById("noteAppTitles"));
        this.setupTokenInput(document.getElementById("emailAppIds"));
        this.setupTokenInput(document.getElementById("emailAppTitles"));

        this.initHistoryFilters();
        this.setView(this.currentView);
        this.startLiveUpdates();
    }
}
