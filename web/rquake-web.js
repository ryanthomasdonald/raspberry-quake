// rquake-web.js - linked into the browser build (--post-js): what Quake
// saves (config.cfg, savegames, recorded demos) kept in the browser's
// IndexedDB, as the Pi keeps it on the SD card.
//
// sys_rquake.c calls Module.rquakeStoreFile(path) whenever it has written
// a file (each is written whole, then renamed into place). The page calls
// Module.rquakeRestore() (a promise) after putting the game's files in the
// file system and before callMain, so Quake finds its config and saves
// where it left them.
//
// Files are keyed by their path in the module's file system (e.g.
// /quake/id1/s0.sav), in the database "rquake", store "files". A page
// that hosts more than one copy of the game can set Module.rquakeStoreName.

(function () {
  function open() {
    return new Promise(function (resolve, reject) {
      if (!self.indexedDB)
        return reject(new Error('no IndexedDB'));
      var req = indexedDB.open(Module['rquakeStoreName'] || 'rquake', 1);
      req.onupgradeneeded = function () { req.result.createObjectStore('files'); };
      req.onsuccess = function () { resolve(req.result); };
      req.onerror = function () { reject(req.error); };
    });
  }

  Module['rquakeStoreFile'] = function (path) {
    var data;
    try {
      data = FS.readFile(path);
    } catch (e) {
      return;
    }
    open().then(function (db) {
      var tx = db.transaction('files', 'readwrite');
      tx.objectStore('files').put(data, path);
      tx.oncomplete = function () { db.close(); };
    }).catch(function (e) {
      console.warn('rquake: couldn\'t keep ' + path + ': ' + e);
    });
  };

  Module['rquakeRestore'] = function () {
    return open().then(function (db) {
      return new Promise(function (resolve) {
        var tx = db.transaction('files', 'readonly');
        var store = tx.objectStore('files');
        var req = store.openCursor();
        var n = 0;
        req.onsuccess = function () {
          var c = req.result;
          if (!c)
            return;
          var path = String(c.key);
          try {
            FS.mkdirTree(path.slice(0, path.lastIndexOf('/')));
            FS.writeFile(path, c.value);
            n++;
          } catch (e) {
            console.warn('rquake: couldn\'t restore ' + path + ': ' + e);
          }
          c.continue();
        };
        tx.oncomplete = function () { db.close(); resolve(n); };
        tx.onerror = function () { db.close(); resolve(n); };
      });
    }).catch(function (e) {
      console.warn('rquake: no saved files: ' + e);
      return 0;
    });
  };
})();
