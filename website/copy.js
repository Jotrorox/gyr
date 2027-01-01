const button = document.getElementById("copy")
const commands = document.getElementById("install")
let reset

button.hidden = false
button.addEventListener("click", async () => {
  try {
    await navigator.clipboard.writeText(commands.textContent)
    button.textContent = "Copied"
  } catch {
    // Leave the commands selected for manual copying if clipboard access is blocked.
    window.getSelection().selectAllChildren(commands)
    button.textContent = "Selected"
  }
  clearTimeout(reset)
  reset = setTimeout(() => {
    button.textContent = "Copy"
  }, 1800)
})
