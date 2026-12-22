const extension = globalThis.browser || chrome;
document.getElementById("policies").onclick = () => extension.runtime.openOptionsPage();
extension.runtime.sendMessage({ type: "settings" }).then(({ grants }) => {
    for (const [tab, grant] of grants) {
        const button = document.createElement("button");
        const update = () => {
            const seconds = Math.ceil((grant.until - Date.now()) / 1000);
            button.textContent = "End " + grant.domain + " · " + Math.floor(seconds / 60) + ":" +
                String(seconds % 60).padStart(2, "0");
            if (seconds <= 0) button.remove();
        };
        update();
        setInterval(update, 1000);
        button.onclick = async () => {
            await extension.runtime.sendMessage({ type: "revoke", tab });
            button.remove();
        };
        document.getElementById("permissions").append(button);
    }
});
