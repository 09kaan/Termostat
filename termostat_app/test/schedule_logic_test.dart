import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:termostat_app/models/schedule.dart';
import 'package:termostat_app/providers/schedule_provider.dart';

void main() {
  ScheduleEntry makeEntry({
    String repeat = 'daily',
    int dayOfWeek = 1,
    TimeOfDay start = const TimeOfDay(hour: 8, minute: 0),
    TimeOfDay end = const TimeOfDay(hour: 10, minute: 0),
    String mode = 'heating_on',
    String? specificDate,
    List<String> excludedDates = const [],
    bool optimumStart = false,
  }) {
    return ScheduleEntry(
      id: '1',
      dayOfWeek: dayOfWeek,
      startTime: start,
      endTime: end,
      targetTemperature: 22.0,
      mode: mode,
      scheduleId: 'sched1',
      repeat: repeat,
      specificDate: specificDate,
      excludedDates: excludedDates,
      optimumStart: optimumStart,
    );
  }

  test('daily schedule matches inside [start, end)', () {
    final entry = makeEntry(
      repeat: 'daily',
      start: const TimeOfDay(hour: 8, minute: 0),
      end: const TimeOfDay(hour: 10, minute: 0),
    );

    expect(
      ScheduleProvider.isEntryActiveAt(entry, DateTime(2026, 12, 4, 7, 59)),
      isFalse,
    );
    expect(
      ScheduleProvider.isEntryActiveAt(entry, DateTime(2026, 12, 4, 8, 0)),
      isTrue,
    );
    expect(
      ScheduleProvider.isEntryActiveAt(entry, DateTime(2026, 12, 4, 9, 30)),
      isTrue,
    );
    expect(
      ScheduleProvider.isEntryActiveAt(entry, DateTime(2026, 12, 4, 10, 0)),
      isFalse,
    );
  });

  test('overnight schedule matches both evening and next morning', () {
    // Friday (weekday 5) 22:00 -> Saturday 06:00
    final entry = makeEntry(
      repeat: 'weekly',
      dayOfWeek: DateTime.friday,
      start: const TimeOfDay(hour: 22, minute: 0),
      end: const TimeOfDay(hour: 6, minute: 0),
    );

    // Friday 21:59 -> false
    expect(
      ScheduleProvider.isEntryActiveAt(entry, DateTime(2026, 12, 4, 21, 59)),
      isFalse,
    );
    // Friday 22:00 -> true
    expect(
      ScheduleProvider.isEntryActiveAt(entry, DateTime(2026, 12, 4, 22, 0)),
      isTrue,
    );
    // Saturday 05:59 -> true
    expect(
      ScheduleProvider.isEntryActiveAt(entry, DateTime(2026, 12, 5, 5, 59)),
      isTrue,
    );
    // Saturday 06:00 -> false
    expect(
      ScheduleProvider.isEntryActiveAt(entry, DateTime(2026, 12, 5, 6, 0)),
      isFalse,
    );
  });

  test('optimum start shifts 25 min earlier including across midnight', () {
    final entry = makeEntry(
      repeat: 'once',
      specificDate: '2026-12-05',
      start: const TimeOfDay(hour: 0, minute: 10),
      end: const TimeOfDay(hour: 2, minute: 0),
      optimumStart: true,
    );

    // Warm weather (>5C): not shifted
    expect(
      ScheduleProvider.isEntryActiveAt(
        entry,
        DateTime(2026, 12, 4, 23, 50),
        outdoorTempCelsius: 10.0,
      ),
      isFalse,
    );

    // Cold weather (<=5C): starts at 23:45 on 2026-12-04
    expect(
      ScheduleProvider.isEntryActiveAt(
        entry,
        DateTime(2026, 12, 4, 23, 44),
        outdoorTempCelsius: 3.0,
      ),
      isFalse,
    );
    expect(
      ScheduleProvider.isEntryActiveAt(
        entry,
        DateTime(2026, 12, 4, 23, 45),
        outdoorTempCelsius: 3.0,
      ),
      isTrue,
    );
    expect(
      ScheduleProvider.isEntryActiveAt(
        entry,
        DateTime(2026, 12, 5, 1, 30),
        outdoorTempCelsius: 3.0,
      ),
      isTrue,
    );
  });

  test('excludedDates blocks active match on that date', () {
    final entry = makeEntry(
      repeat: 'daily',
      excludedDates: ['2026-12-04'],
    );
    expect(
      ScheduleProvider.isEntryActiveAt(entry, DateTime(2026, 12, 4, 9, 0)),
      isFalse,
    );
    expect(
      ScheduleProvider.isEntryActiveAt(entry, DateTime(2026, 12, 5, 9, 0)),
      isTrue,
    );
  });
}
