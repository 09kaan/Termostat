import 'package:flutter/foundation.dart';
import 'package:flutter/material.dart';
import 'package:firebase_database/firebase_database.dart';
import '../models/schedule.dart';
import '../providers/thermostat_provider.dart';
import 'dart:async';

class ScheduleProvider with ChangeNotifier {
  final DatabaseReference _database = FirebaseDatabase.instance.ref();
  List<Schedule> _schedules = [];
  bool _isLoading = false;
  String? _error;
  StreamSubscription<DatabaseEvent>? _schedulesSub;

  List<Schedule> get schedules => _schedules;
  bool get isLoading => _isLoading;
  String? get error => _error;

  void _applySnapshotValue(dynamic value) {
    if (value is Map) {
      _schedules = value.entries.where((entry) => entry.value is Map).map((entry) {
        final scheduleData = Map<String, dynamic>.from(entry.value as Map);
        scheduleData['id'] = entry.key;
        return Schedule.fromJson(scheduleData);
      }).toList();
    } else {
      _schedules = [];
    }
  }

  Future<void> loadSchedules() async {
    _isLoading = true;
    _error = null;
    notifyListeners();
    try {
      final snapshot = await _database.child('schedules').get();
      _applySnapshotValue(snapshot.exists ? snapshot.value : null);
      _schedulesSub ??= _database.child('schedules').onValue.listen((event) {
        _applySnapshotValue(event.snapshot.exists ? event.snapshot.value : null);
        _error = null;
        notifyListeners();
      }, onError: (Object _) {});
    } catch (e) {
      _error = 'Programlar yüklenemedi: $e';
    } finally {
      _isLoading = false;
      notifyListeners();
    }
  }

  /// Eğer hiç program yoksa varsayılan bir "Ana Program" oluşturup döner.
  Future<Schedule?> ensureDefaultSchedule() async {
    if (_schedules.isNotEmpty) return _schedules.first;
    try {
      final newRef = _database.child('schedules').push();
      final defaultSchedule = Schedule(
        id: newRef.key!,
        name: 'Ana Program',
        entries: [],
        isEnabled: true,
      );
      await newRef.set(defaultSchedule.toJson());
      _schedules.add(defaultSchedule);
      notifyListeners();
      return defaultSchedule;
    } catch (e) {
      _error = 'Varsayılan program oluşturulamadı: $e';
      notifyListeners();
      return null;
    }
  }

  Future<void> addSchedule(Schedule schedule) async {
    _isLoading = true;
    _error = null;
    notifyListeners();
    try {
      final newRef = _database.child('schedules').push();
      final newSchedule = schedule.copyWith(id: newRef.key!);
      await newRef.set(newSchedule.toJson());
      _schedules.add(newSchedule);
    } catch (e) {
      _error = 'Program eklenemedi: $e';
    } finally {
      _isLoading = false;
      notifyListeners();
    }
  }

  Future<void> updateSchedule(Schedule schedule) async {
    _isLoading = true;
    _error = null;
    notifyListeners();
    try {
      await _database
          .child('schedules/${schedule.id}')
          .update(schedule.toJson());
      final index = _schedules.indexWhere((s) => s.id == schedule.id);
      if (index != -1) {
        _schedules[index] = schedule;
      }
    } catch (e) {
      _error = 'Program güncellenemedi: $e';
    } finally {
      _isLoading = false;
      notifyListeners();
    }
  }

  Future<void> deleteSchedule(String scheduleId) async {
    _isLoading = true;
    _error = null;
    notifyListeners();
    try {
      await _database.child('schedules/$scheduleId').remove();
      _schedules.removeWhere((s) => s.id == scheduleId);
      _error = null;
    } catch (e) {
      _error = 'Program silinemedi: $e';
    } finally {
      _isLoading = false;
      notifyListeners();
    }
  }

  Future<void> toggleSchedule(String scheduleId, bool enabled) async {
    try {
      final schedule = _schedules.firstWhere((s) => s.id == scheduleId);
      final updatedSchedule = schedule.copyWith(isEnabled: enabled);
      await updateSchedule(updatedSchedule);
    } catch (e) {
      _error = 'Program durumu değiştirilemedi: $e';
      notifyListeners();
    }
  }

  Future<void> addEntryToSchedule(
      String scheduleId, ScheduleEntry entry) async {
    _isLoading = true;
    _error = null;
    notifyListeners();
    try {
      final scheduleIndex = _schedules.indexWhere((s) => s.id == scheduleId);
      if (scheduleIndex != -1) {
        final updatedEntries =
            List<ScheduleEntry>.from(_schedules[scheduleIndex].entries);
        updatedEntries.add(entry);
        final updatedSchedule =
            _schedules[scheduleIndex].copyWith(entries: updatedEntries);

        await _database
            .child('schedules/$scheduleId/entries')
            .set(updatedEntries.map((e) => e.toJson()).toList());

        _schedules[scheduleIndex] = updatedSchedule;
      } else {
        _error = 'Program bulunamadı';
      }
    } catch (e) {
      _error = 'Zamanlama eklenemedi: $e';
    } finally {
      _isLoading = false;
      notifyListeners();
    }
  }

  Future<void> updateEntryInSchedule(
      String scheduleId, ScheduleEntry entry) async {
    _isLoading = true;
    _error = null;
    notifyListeners();
    try {
      final scheduleIndex = _schedules.indexWhere((s) => s.id == scheduleId);
      if (scheduleIndex != -1) {
        final updatedEntries =
            List<ScheduleEntry>.from(_schedules[scheduleIndex].entries);
        final entryIndex = updatedEntries.indexWhere((e) => e.id == entry.id);
        if (entryIndex != -1) {
          updatedEntries[entryIndex] = entry;
          final updatedSchedule =
              _schedules[scheduleIndex].copyWith(entries: updatedEntries);

          await _database
              .child('schedules/$scheduleId/entries')
              .set(updatedEntries.map((e) => e.toJson()).toList());

          _schedules[scheduleIndex] = updatedSchedule;
        } else {
          _error = 'Zamanlama kaydı bulunamadı';
        }
      } else {
        _error = 'Program bulunamadı';
      }
    } catch (e) {
      _error = 'Zamanlama güncellenemedi: $e';
    } finally {
      _isLoading = false;
      notifyListeners();
    }
  }

  Future<void> removeEntryFromSchedule(
      String scheduleId, String entryId) async {
    _isLoading = true;
    _error = null;
    notifyListeners();
    try {
      final scheduleIndex = _schedules.indexWhere((s) => s.id == scheduleId);
      if (scheduleIndex != -1) {
        final updatedEntries =
            List<ScheduleEntry>.from(_schedules[scheduleIndex].entries)
                .where((e) => e.id != entryId)
                .toList();
        final updatedSchedule =
            _schedules[scheduleIndex].copyWith(entries: updatedEntries);

        await _database
            .child('schedules/$scheduleId/entries')
            .set(updatedEntries.map((e) => e.toJson()).toList());

        _schedules[scheduleIndex] = updatedSchedule;
      } else {
        _error = 'Program bulunamadı';
      }
    } catch (e) {
      _error = 'Zamanlama silinemedi: $e';
    } finally {
      _isLoading = false;
      notifyListeners();
    }
  }

  void clearError() {
    _error = null;
    notifyListeners();
  }

  static bool _matchesDay(ScheduleEntry entry, DateTime day) {
    final formatted =
        '${day.year}-${day.month.toString().padLeft(2, '0')}-${day.day.toString().padLeft(2, '0')}';
    if (entry.excludedDates.contains(formatted)) return false;
    if (entry.repeat == 'daily') return true;
    if (entry.repeat == 'weekly') return entry.dayOfWeek == day.weekday;
    if (entry.repeat == 'once' && entry.specificDate != null) {
      final specific = DateTime.tryParse(entry.specificDate!);
      return specific != null &&
          specific.year == day.year &&
          specific.month == day.month &&
          specific.day == day.day;
    }
    return false;
  }

  static bool isEntryActiveAt(
    ScheduleEntry entry,
    DateTime now, {
    double? outdoorTempCelsius,
    bool globalOptimumStart = false,
  }) {
    final nowMin = now.hour * 60 + now.minute;
    var startMin = entry.startTime.hour * 60 + entry.startTime.minute;
    final endMin = entry.endTime.hour * 60 + entry.endTime.minute;

    final isColdWeather =
        outdoorTempCelsius != null && outdoorTempCelsius <= 5.0;
    final useOptimum = (entry.optimumStart || globalOptimumStart) &&
        (entry.mode == 'heating_on' || entry.mode == 'heat');

    var shiftedAcrossMidnight = false;
    if (useOptimum && isColdWeather) {
      startMin -= 25;
      if (startMin < 0) {
        startMin += 1440;
        shiftedAcrossMidnight = true;
      }
    }

    if (endMin == startMin) return false;

    final today = DateTime(now.year, now.month, now.day);
    final yesterday = today.subtract(const Duration(days: 1));
    final tomorrow = today.add(const Duration(days: 1));

    final matchToday = _matchesDay(entry, today);
    final matchYesterday = _matchesDay(entry, yesterday);
    final matchTomorrow = _matchesDay(entry, tomorrow);

    final overnight = shiftedAcrossMidnight || endMin < startMin;
    if (!overnight) {
      return matchToday && nowMin >= startMin && nowMin < endMin;
    }

    final eveningMatches = shiftedAcrossMidnight ? matchTomorrow : matchToday;
    final morningMatches = shiftedAcrossMidnight ? matchToday : matchYesterday;
    return (eveningMatches && nowMin >= startMin) ||
        (morningMatches && nowMin < endMin);
  }

  /// Aktif zamanlamayı bulur. Dış hava sıcaklığı <= 5°C ise ve kayıtta (veya genel ayarda)
  /// Optimum Start açıksa başlangıç saatini 25 dakika öne çeker.
  ScheduleEntry? findActiveScheduleEntry({
    double? outdoorTempCelsius,
    bool globalOptimumStart = false,
    DateTime? now,
  }) {
    final current = now ?? DateTime.now();
    ScheduleEntry? activeEntry;

    for (final schedule in _schedules) {
      if (!schedule.isEnabled) continue;
      for (final entry in schedule.entries) {
        if (!entry.isEnabled) continue;
        if (isEntryActiveAt(
          entry,
          current,
          outdoorTempCelsius: outdoorTempCelsius,
          globalOptimumStart: globalOptimumStart,
        )) {
          activeEntry = entry;
        }
      }
    }

    return activeEntry;
  }

  void startScheduleChecker(ThermostatProvider thermostatProvider) {
    // V10: ESP32 alone executes schedules.
    _timer?.cancel();
  }

  void stopScheduleChecker() {
    _timer?.cancel();
  }

  @override
  void dispose() {
    _timer?.cancel();
    _schedulesSub?.cancel();
    super.dispose();
  }

  Timer? _timer;
}
