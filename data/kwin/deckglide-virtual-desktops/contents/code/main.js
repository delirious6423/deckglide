// SPDX-License-Identifier: Apache-2.0
const MAX_DESKTOPS = 10;

function nextDesktop() {
    const count = workspace.desktops.length;
    const idx = workspace.desktops.indexOf(workspace.currentDesktop);
    if (idx < 0) {
        if (count > 0) workspace.currentDesktop = workspace.desktops[0];
        return;
    }
    if (idx < count - 1) {
        workspace.currentDesktop = workspace.desktops[idx + 1];
    } else if (count < MAX_DESKTOPS) {
        workspace.createDesktop(count, "");
        workspace.currentDesktop = workspace.desktops[count];
    } else {
        workspace.currentDesktop = workspace.desktops[0];
    }
}

function previousDesktop() {
    const count = workspace.desktops.length;
    if (count === 0) return;
    const idx = workspace.desktops.indexOf(workspace.currentDesktop);
    if (idx < 0) {
        workspace.currentDesktop = workspace.desktops[0];
        return;
    }
    const nidx = (idx - 1 + count) % count;
    workspace.currentDesktop = workspace.desktops[nidx];
}

function removeCurrentDesktop() {
    const desktops = workspace.desktops;
    if (desktops.length <= 1) return;
    const idx = desktops.indexOf(workspace.currentDesktop);
    if (idx < 0) return;
    const current = workspace.currentDesktop;
    const occupied = workspace.stackingOrder.some(
        (w) => w.desktops.includes(current));
    if (occupied) return;
    workspace.currentDesktop = desktops[idx === 0 ? 1 : idx - 1];
    workspace.removeDesktop(current);
}

registerShortcut("DeckGlide: Next Desktop", "DeckGlide: Next Desktop", "", nextDesktop);
registerShortcut("DeckGlide: Previous Desktop", "DeckGlide: Previous Desktop", "", previousDesktop);
registerShortcut("DeckGlide: Remove Current Desktop", "DeckGlide: Remove Current Desktop", "", removeCurrentDesktop);
