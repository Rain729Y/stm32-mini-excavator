"use strict";

const connectButton = document.querySelector("#connect");
const previewButton = document.querySelector("#preview");
const autoButton = document.querySelector("#auto-start");
const autoStatus = document.querySelector("#auto-status");
const driveStick = document.querySelector("#drive-stick");
const speedSlider = document.querySelector("#speed");
const speedValue = document.querySelector("#speed-value");
const moveButtons = [...document.querySelectorAll("[data-move]")];
const channelOutputs = [...document.querySelectorAll("#channels output")];
const connectionState = document.querySelector("#connection-state");
const notice = document.querySelector("#notice");
const reply = document.querySelector("#reply");
const encoder = new TextEncoder();
const heldControls = new Map();
const heartbeatMs = 100;
const webSerial = window.isSecureContext ? navigator.serial : null;

// M order: left track, right track, swing, boom, stick, bucket.
const moves = {
  lift:      [ 0,   0,   0,  1,  1,  0],
  lower:     [ 0,   0,   0, -1, -1,  0],
  swingLeft: [ 0,   0,   1,  0,  0,  0],
  swingRight:[ 0,   0,  -1,  0,  0,  0],
  boomUp:    [ 0,   0,   0,  1,  0,  0],
  boomDown:  [ 0,   0,   0, -1,  0,  0],
  stickUp:   [ 0,   0,   0,  0,  1,  0],
  stickDown: [ 0,   0,   0,  0, -1,  0],
  open:      [ 0,   0,   0,  0,  0,  1],
  close:     [ 0,   0,   0,  0,  0, -1],
};

const automaticStages = [
  {name: "前进", duration: 2000, values: [1, 1, 0, 0, 0, 0]},
  {name: "铲斗张开", duration: 3640, values: moves.open},
  {name: "大臂和小臂下放", duration: 1430, values: moves.lower},
  {name: "挖掘", duration: 4290, values: [0, 0, 0, 0, -1, -1]},
  {name: "大臂和小臂抬升", duration: 1430, values: moves.lift},
  {name: "俯视顺时针回转", duration: 1820, values: moves.swingRight},
  {name: "卸沙", duration: 3640, values: [0, 0, 0, 0, 1, 1]},
];
const stagePauseMs = 300;
const prepareMs = 3000;

let mode = "idle";
let frame = "STOP";
let stickPointer = null;
let link = null;
let autoRun = null;

function canControl() {
  return mode === "connected" || mode === "preview";
}

function canDrive() {
  return canControl() && !autoRun;
}

function updateControlAvailability() {
  moveButtons.forEach(button => { button.disabled = !canDrive(); });
  driveStick.setAttribute("aria-disabled", String(!canDrive()));
  autoButton.disabled = !canDrive();
  speedSlider.disabled = Boolean(autoRun);
}

function showMode(nextMode, message) {
  mode = nextMode;
  const labels = {idle: "未连接", busy: "连接处理中", connected: "串口已连接", preview: "预览模式"};
  connectionState.dataset.state = mode;
  connectionState.querySelector("span").textContent = labels[mode];
  updateControlAvailability();
  connectButton.disabled = mode === "busy" || !webSerial;
  connectButton.textContent = mode === "connected" ? "断开串口" : "连接串口";
  previewButton.disabled = mode === "busy" || mode === "connected";
  previewButton.textContent = mode === "preview" ? "退出预览" : "离线预览";
  notice.textContent = message;
}

function renderFrame(values) {
  channelOutputs.forEach((output, index) => {
    const value = values[index];
    output.value = value > 0 ? `+${value}` : String(value);
    output.classList.toggle("active", value !== 0);
  });
  const sections = [
    ["drive-state", values[0] !== 0 || values[1] !== 0],
    ["arm-state", values.slice(2).some(value => value !== 0)],
  ];
  sections.forEach(([id, active]) => {
    const status = document.getElementById(id);
    status.textContent = active ? "有给定" : "静止";
    status.classList.toggle("active", active);
  });
  document.querySelector("#outgoing").textContent = frame;
}

function updateFrame(forceStop = false) {
  const values = [0, 0, 0, 0, 0, 0];
  const limit = Number(speedSlider.value);
  speedValue.value = String(limit);
  for (const controls of heldControls.values()) {
    controls.forEach((value, index) => {
      if (value !== 0) values[index] = Math.sign(value) * Math.round(limit * Math.abs(value));
    });
  }
  const nextFrame = values.some(value => value !== 0) ? `M ${values.join(" ")}` : "STOP";
  const changed = frame !== nextFrame;
  frame = nextFrame;
  renderFrame(values);
  if (mode === "connected" && (changed || forceStop)) queueFrame(link, frame);
}

function moveKnob(x, y) {
  driveStick.style.setProperty("--dx", `${x}px`);
  driveStick.style.setProperty("--dy", `${y}px`);
}

function stopAll(automaticResult = "stopped") {
  if (autoRun) {
    clearTimeout(autoRun.timer);
    autoRun = null;
    updateControlAvailability();
    if (automaticResult === "done") {
      showAutomaticStatus("done", "运行结束 · 可手动回位");
    } else {
      showAutomaticStatus("stopped", "自动作业已停止 · 可手动回位");
    }
  }
  heldControls.clear();
  stickPointer = null;
  driveStick.classList.remove("held");
  moveKnob(0, 0);
  moveButtons.forEach(button => button.classList.remove("held"));
  updateFrame(true);
}

function showAutomaticStatus(state, message) {
  autoStatus.dataset.state = state;
  autoStatus.textContent = message;
}

function scheduleAutomatic(duration, next) {
  const run = autoRun;
  run.deadline = performance.now() + duration;
  run.timer = setTimeout(() => {
    if (autoRun !== run) return;
    if (!canControl() || document.hidden || performance.now() - run.deadline >= stagePauseMs) {
      stopAll();
      return;
    }
    next();
  }, duration);
}

function runAutomaticStage(index) {
  const stage = automaticStages[index];
  const stageNumber = index + 1;
  const total = automaticStages.length;
  showAutomaticStatus("running", `运行中 · ${stageNumber}/${total} ${stage.name} · ${stage.duration / 1000} 秒`);
  heldControls.set(autoButton, stage.values);
  updateFrame();
  scheduleAutomatic(stage.duration, () => {
    if (stageNumber === total) {
      stopAll("done");
      return;
    }
    showAutomaticStatus("running", `运行中 · ${stageNumber}/${total} 已完成 · 间隔 0.3 秒`);
    heldControls.delete(autoButton);
    updateFrame();
    scheduleAutomatic(stagePauseMs, () => runAutomaticStage(index + 1));
  });
}

autoButton.addEventListener("click", () => {
  if (!canDrive() || document.hidden) return;
  stopAll();
  autoRun = {timer: null, deadline: 0};
  updateControlAvailability();
  showAutomaticStatus("running", `运行中 · 准备等待 ${prepareMs / 1000} 秒`);
  scheduleAutomatic(prepareMs, () => runAutomaticStage(0));
});

function updateDriveStick(event) {
  const rect = driveStick.getBoundingClientRect();
  const radius = rect.width * 0.32;
  let x = (event.clientX - rect.left - rect.width / 2) / radius;
  let y = (rect.top + rect.height / 2 - event.clientY) / radius;
  const length = Math.hypot(x, y);
  if (length > 1) {
    x /= length;
    y /= length;
  }
  moveKnob(x * radius, -y * radius);

  const deadZone = 0.10;
  const magnitude = Math.max(0, (Math.min(1, length) - deadZone) / (1 - deadZone));
  const left = y + x;
  const right = y - x;
  const divisor = Math.max(Math.abs(left), Math.abs(right), 1e-6);
  heldControls.set(driveStick, [magnitude * (left / divisor), magnitude * (right / divisor), 0, 0, 0, 0]);
  updateFrame();
}

driveStick.addEventListener("pointerdown", event => {
  if (!canDrive() || event.button !== 0 || stickPointer !== null) return;
  event.preventDefault();
  stickPointer = event.pointerId;
  driveStick.setPointerCapture(event.pointerId);
  driveStick.classList.add("held");
  updateDriveStick(event);
});
driveStick.addEventListener("pointermove", event => {
  if (stickPointer === event.pointerId) updateDriveStick(event);
});
for (const type of ["pointerup", "pointercancel", "lostpointercapture"]) {
  driveStick.addEventListener(type, event => {
    if (stickPointer !== event.pointerId) return;
    stickPointer = null;
    heldControls.delete(driveStick);
    driveStick.classList.remove("held");
    moveKnob(0, 0);
    updateFrame();
  });
}

for (const button of moveButtons) {
  let pointer = null;
  const press = () => {
    if (!canDrive() || heldControls.has(button)) return;
    heldControls.set(button, moves[button.dataset.move]);
    button.classList.add("held");
    updateFrame();
  };
  const release = () => {
    const wasHeld = heldControls.delete(button);
    button.classList.remove("held");
    if (wasHeld) updateFrame();
  };
  button.addEventListener("pointerdown", event => {
    if (!canDrive() || event.button !== 0 || pointer !== null) return;
    event.preventDefault();
    pointer = event.pointerId;
    button.setPointerCapture(pointer);
    press();
  });
  for (const type of ["pointerup", "pointercancel", "lostpointercapture"]) {
    button.addEventListener(type, event => {
      if (pointer !== event.pointerId) return;
      pointer = null;
      release();
    });
  }
  button.addEventListener("keydown", event => {
    if (event.key !== " " && event.key !== "Enter") return;
    event.preventDefault();
    if (!event.repeat && pointer === null) press();
  });
  button.addEventListener("keyup", event => {
    if ((event.key === " " || event.key === "Enter") && pointer === null) release();
  });
  button.addEventListener("blur", () => {
    if (pointer === null) release();
  });
}

// While a write is in progress, keep only the latest command. STOP takes priority.
function queueFrame(connection, message) {
  if (!connection || connection.closing) return;
  if (connection.pending === "STOP" && message !== "STOP") return;
  connection.pending = message;
  if (!connection.writing) connection.writing = drain(connection);
}

async function drain(connection) {
  try {
    while (connection.pending !== null) {
      const message = connection.pending;
      connection.pending = null;
      await connection.writer.write(encoder.encode(`${message}\r\n`));
    }
  } catch {
    connection.pending = null;
    if (!connection.closing) void closeSerial("串口发送失败，已停止控制。请重新连接。", false);
  } finally {
    connection.writing = null;
  }
}

async function readLines(connection) {
  const decoder = new TextDecoder();
  let buffer = "";
  try {
    while (!connection.closing) {
      const {value, done} = await connection.reader.read();
      if (done) break;
      buffer += decoder.decode(value, {stream: true});
      const lines = buffer.split(/[\r\n]/);
      buffer = lines.pop().slice(-160);
      for (const line of lines) {
        if (!line) continue;
        reply.textContent = line.slice(0, 160);
        if (line === "OK") connection.confirm(true);
        if (line.startsWith("ERR") && mode === "connected" && (frame !== "STOP" || autoRun)) {
          stopAll();
          notice.textContent = "STM32 返回错误，已停止。可松开控件后重新操作。";
        }
      }
    }
  } catch {
    // Unplugging the adapter can reject the read in progress.
  }
  if (!connection.closing) void closeSerial("串口读取中断，已停止控制。请重新连接。", false);
}

async function closeSerial(message, sendStop = true) {
  const connection = link;
  if (!connection || connection.closing) return;
  showMode("busy", "正在关闭串口…");
  stopAll();
  if (sendStop) queueFrame(connection, "STOP");
  connection.closing = true;
  connection.confirm(false);
  await connection.writing;
  await connection.reader.cancel().catch(() => {});
  await connection.reading;
  connection.reader.releaseLock();
  connection.writer.releaseLock();
  await connection.port.close().catch(() => {});
  link = null;
  showMode("idle", message);
}

async function openSerial() {
  if (!webSerial || mode === "busy") return;
  if (mode === "connected") {
    await closeSerial("串口已断开。");
    return;
  }
  stopAll();
  showMode("busy", "请选择 USB 转串口对应的 COM 口。");
  reply.textContent = "等待 STM32 回复";
  try {
    const port = await webSerial.requestPort();
    await port.open({baudRate: 115200, dataBits: 8, stopBits: 1, parity: "none", flowControl: "none"});
    const connection = {
      port, reader: port.readable.getReader(), writer: port.writable.getWriter(),
      writing: null, pending: null, closing: false,
    };
    link = connection;
    const confirmed = new Promise(resolve => { connection.confirm = resolve; });
    connection.reading = readLines(connection);
    queueFrame(connection, "\r\nSTOP");
    const timer = setTimeout(() => connection.confirm(false), 1500);
    const ready = await confirmed;
    clearTimeout(timer);
    if (connection.closing) return;
    if (!ready) {
      await closeSerial("未收到 STM32 的 OK。请核对 COM 口、串口接线和 STM32 供电。", false);
      return;
    }
    showMode("connected", "已收到 STM32 回复，可以开始操作。");
  } catch (error) {
    showMode("idle", error.name === "NotFoundError"
      ? "尚未选择串口。"
      : "串口打开失败。请关掉占用 COM 口的串口助手，再重新连接。");
  }
}

connectButton.addEventListener("click", openSerial);
previewButton.addEventListener("click", () => {
  stopAll();
  if (mode === "preview") {
    showMode("idle", "连接 USB 转串口，或先用离线预览试操作。");
    reply.textContent = "等待串口回复";
  } else {
    showMode("preview", "离线预览中，所有动作仅更新屏幕给定值。");
    reply.textContent = "离线预览";
  }
});
speedSlider.addEventListener("input", () => updateFrame());
document.querySelector("#stop").addEventListener("click", stopAll);
document.addEventListener("keydown", event => {
  if (event.key === "Escape") stopAll();
});
window.addEventListener("blur", stopAll);
window.addEventListener("pagehide", stopAll);
document.addEventListener("visibilitychange", () => {
  if (document.hidden) stopAll();
});
webSerial?.addEventListener("disconnect", event => {
  if (link?.port === event.target) void closeSerial("USB 转串口已拔出，控制已停止。", false);
});
setInterval(() => {
  if (autoRun && performance.now() >= autoRun.deadline) return;
  if (mode === "connected" && frame !== "STOP") queueFrame(link, frame);
}, heartbeatMs);

showMode("idle", webSerial
  ? "连接 USB 转串口，或先用离线预览试操作。"
  : "请用桌面 Chrome 或 Edge 打开本地网页。你也可以先试离线预览。");
