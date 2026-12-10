import { loadLiveSnapshot } from "../api/client.js";

export function connectLive(onSnapshot, onConnection) {
    let stream;
    let fallback;
    let retry;
    let generation = 0;
    let connected = false;

    const stop = () => {
        generation++;
        connected = false;
        stream?.close();
        stream = undefined;
        clearTimeout(fallback);
        clearTimeout(retry);
        fallback = retry = undefined;
    };
    const start = () => {
        if (document.hidden || stream) return;
        const attempt = ++generation;
        const recover = async () => {
            fallback = undefined;
            try {
                const snapshot = await loadLiveSnapshot();
                if (attempt === generation && !connected && snapshot?.behavior) onSnapshot(snapshot);
            } catch {
                // EventSource handles reconnecting while the service is unavailable.
            }
            if (attempt === generation && !connected) {
                fallback = setTimeout(recover, 15000);
                if (stream.readyState === EventSource.CLOSED && !retry) {
                    retry = setTimeout(() => {
                        stop();
                        start();
                    }, 30000);
                }
            }
        };
        stream = new EventSource("/api/v1/stream");
        stream.onmessage = (event) => {
            if (attempt !== generation) return;
            try {
                const snapshot = JSON.parse(event.data);
                connected = true;
                clearTimeout(fallback);
                fallback = undefined;
                onConnection(true);
                onSnapshot(snapshot);
            } catch (error) {
                console.error("Invalid Concentrate stream update", error);
            }
        };
        stream.onerror = () => {
            if (attempt !== generation) return;
            connected = false;
            onConnection(false);
            if (!fallback) fallback = setTimeout(recover, 1200);
        };
    };

    document.addEventListener("visibilitychange", () => document.hidden ? stop() : start());
    window.addEventListener("pagehide", stop);
    window.addEventListener("pageshow", start);
    start();
}
