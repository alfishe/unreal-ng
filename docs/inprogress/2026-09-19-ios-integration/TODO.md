# TODO — iOS integration

Plan: [PLAN.md](../PLAN.md) #47.

- [x] WebAPI media upload (`3250b1af`)
- [x] The `ios-client` branch ported to `apps/ios-client/` on the current core (2026-12-04): embed C API, app, `scripts/build.sh`; checked in the iPhone simulator
- [ ] Game controllers ([design](ios-gamecontroller-design.md))
  - [x] Phase 1: the controllers library on iOS (GameController backend), the embed runs the service, built-in profiles, HUD
  - [x] Phase 2: the core's `HostInputSession` shared with unreal-qt (haptics and gate, the program context, the automatic connector, the automation `controllers` verbs)
  - [ ] A pad's press reaching the Kempston port checked by hand in the simulator
  - [ ] Rumble, light and battery on a device
- [ ] A run on a real iPhone / iPad (signed build, `DEVELOPMENT_TEAM`)
