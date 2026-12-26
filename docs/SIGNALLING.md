# Signalling of the DAB multiplex

What `multiplex.conf` can put in the Fast Information Channel, after ETSI EN 300 401, ETSI TS 101 756 and ETSI TS 103 176. The files are UTF-8. A complete example is `examples/multiplex_signalling.conf`. It makes bytes on a computer: nothing has been transmitted or received, and no receiver has been tried.

## Large multiplexes

The FIC of mode I holds 360 bytes of information in 96 ms. A multiplex of up to about 20 services sends its whole
configuration (FIG 0/1, 0/2 and the rest of it) in every 96 ms. A larger one that leaves no room for the labels once per
second sends it in two halves, the whole of it every 192 ms; FIG 0/0 stays in every 96 ms. The design load of 24 to 32
services with labels, programme type, language and slideshow fits this way. It has been checked with the software of this
project, not with a DAB+ receiver.

## Sections and keys

| Section | Keys | FIG |
|---|---|---|
| `[ensemble]` | `id`, `label`, `short_label`, `alarm` | 0/0, 1/0 |
| | `extended_label`, `extended_short_label`, `extended_label_form` | 2/0 |
| | `ecc`, `lto_half_hours`, `international_table` | 0/9 |
| | `date_time = on` | 0/10 |
| | `reconfiguration_count` | 0/7 |
| `[subchannel N]` | `bitrate_kbps`, `protection`, `level` | 0/1 |
| | `fec_scheme` (packet data only, 0 or 1) | 0/14 |
| `[service SID]` | `label`, `short_label`, `component = N dab+`, `dab` or `packet` | 0/2, 1/1, 1/5 |
| | `extended_label`, `extended_short_label` | 2/1, 2/5 |
| | `language`, `programme_type` | 0/5, 0/17 |
| | `announcements`, `clusters` (at most 7) | 0/18 |
| | `slideshow = on` | 0/8, 0/13 |
| | `ecc` (when it differs from that of the ensemble) | 0/9 |
| `[component SID N]` | `label`, `short_label`, `extended_label`, `language` (N from 1) | 0/8, 1/4, 2/4, 0/5 |
| | packet mode: `scid`, `packet_address`, `data_type` (60 is MOT), `data_groups`, `user_application` (`slideshow`, `spi`, `tpeg`, `journaline` or a number in hexadecimal) | 0/3, 0/13 |
| `[linkage LSN]` | `service`, `kind = hard` or `soft`, `active`, `dab`, `fm`, `drm` (identifiers in hexadecimal; `E1:4003` gives another country code) | 0/6 |
| `[frequency dab|fm|drm|amss ID]` | `khz`, `continuity`, `adjacent` (DAB), `other_ensemble` (worked out when not given) | 0/21 |
| `[other_service SID]` | `ensembles` | 0/24 |
| `[change SID N]` | `change = added`, `removed`, `removed-everywhere` or `moved`; `part_time`, `date`, `time`, `new_service`, `new_ensemble` | 0/20 |

`N` in `[component SID N]` and `[change SID N]` is the position of the component in its service, from 0. A service with a 16-bit SId has audio as primary component; a data service has an SId of more than 16 bits and a packet data component. SIds, linkage set numbers and identifiers are hexadecimal.

## Labels

`label` uses the characters of the EBU Latin set of ETSI TS 101 756 (accents, the tilde of Spanish and Portuguese, currency signs and more) and is always sent, in FIG 1. `extended_label` is any text of up to 16 characters and 32 bytes; it is sent as well, in FIG 2, as UTF-8 or UTF-16, whichever is shorter. A receiver that cannot show it keeps the `label`.

By default FIG 2 has the text control field of ETSI TS 103 176 (writing direction, contextual and combining characters, found from the characters). `extended_label_form = character-flags` sends the older form of ETSI EN 300 401 with a short label, for equipment that only reads that one.

## What is on now: `control_file`

`synwave-muxd` reads the file named by `control_file` about once a second:

```
# cluster type sub-channel
1 traffic 1
255 alarm 1
# programme type that follows what a service plays
pty 4001 4
```

An announcement has one type and its own cluster; alarms use cluster 255 and need `alarm = on`. It is signalled in every 96 ms for its first 5 s, then once a second, and as ended for 2 s after its line is removed. A `pty` line is for a service with a `programme_type`, and sends it with the dynamic flag until the line is removed. A file with a line that is not allowed changes nothing (`control_errors` in the state).

## Repetition

The multiplex configuration goes out every 96 ms. Labels and service information go out at least once a second, and the service following databases at least every 10 s; the room that is left repeats them more often. A configuration that cannot keep those rates is refused when it is read. FIG 0/10 is left out while the time reference is lost.

## Not done

The packets of packet mode are not made here: the sub-channel carries what its input gives, and `fec_scheme = 1` needs packets that already have that protection. Announcements of other ensembles (FIG 0/25 and 0/26), change event indications of the databases, stream mode data services, conditional access and TII are not made. A change of the organisation is announced in FIG 0/0 ahead of time only with `reconfiguration = on` (see `RUNNING.md`); without it, it needs a restart.
