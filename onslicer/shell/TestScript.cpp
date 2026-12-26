#include "TestScript.hpp"

#include "libslic3r/onslicer/Json.hpp"

namespace Onslicer {

using json = nlohmann::json;

static const char *const HEAD = R"js((async () => {
  const post = message => window.wx.postMessage(JSON.stringify(message));
  const log = value => post({v: 1, type: 'test.log', payload: {text: typeof value === 'string' ? value : JSON.stringify(value)}});
  const waiting = [];
  const host = window.onslicerHost, receive = host.receive;
  window.onslicerHost = Object.assign({}, host, {receive(message) {
    for (const w of waiting.slice()) if (w.fits(message)) { waiting.splice(waiting.indexOf(w), 1); w.done(message); }
    return receive.call(host, message);
  }});
  const expect = (fits, seconds) => new Promise((resolve, reject) => {
    const w = {fits, done: m => { clearTimeout(timer); resolve(m); }};
    const timer = setTimeout(() => { waiting.splice(waiting.indexOf(w), 1); reject(new Error('no answer')); }, seconds * 1000);
    waiting.push(w);
  });
  let next = 1;
  const send = (type, payload = {}, seconds = 30) => {
    const id = 'test' + next++, answer = expect(m => m.type === 'host.result' && m.id === id, seconds);
    post({v: 1, id, type, payload});
    return answer;
  };
  const app = async action => { const r = await send('test.app', {action}); if (!r.ok) throw new Error(r.error); return r.value; };
  const wait = (type, seconds = 30) => expect(m => m.type === type, seconds);
  const sleep = seconds => new Promise(r => setTimeout(r, seconds * 1000));
  try {
)js";

static const char *const TAIL = R"js(
    log('done');
  } catch (e) { log('failed: ' + e); }
})();)js";

std::string wrap_test_script(const std::string &script) { return HEAD + script + TAIL; }

static bool read_text(const std::string &message, const char *type, const char *name, std::string &id, std::string &text)
{
    const json root = Slic3r::Recut::parse_json(message);
    if (!root.is_object() || !root.contains("type") || root["type"] != type || !root.contains("payload") || !root["payload"].is_object())
        return false;
    const json &payload = root["payload"];
    id                  = root.contains("id") && root["id"].is_string() ? root["id"].get<std::string>() : std::string();
    text                = payload.contains(name) && payload[name].is_string() ? payload[name].get<std::string>() : std::string();
    return true;
}

bool read_test_log(const std::string &message, std::string &text)
{
    std::string id;
    return read_text(message, "test.log", "text", id, text);
}

bool read_test_action(const std::string &message, std::string &id, std::string &action) { return read_text(message, "test.app", "action", id, action); }

} // namespace Onslicer
