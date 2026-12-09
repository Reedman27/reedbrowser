// Proton Pass / Bitwarden style: put an extension page into the website as an iframe.
const f = document.createElement("iframe");
f.src = browser.runtime.getURL("frame.html");
f.style.cssText = "width:300px;height:60px;border:1px solid #888";
document.body.appendChild(f);
