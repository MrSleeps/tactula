  // IANA TZif recurring rules, grouped by equivalent POSIX rule. Keep local:
  // no geolocation, external request, or guessing from today's UTC offset.
  // Zones with irregular future transitions (e.g. Morocco, Palestine) are
  // intentionally not guessed. Numeric abbreviations use STD/DST for newlib.
  const timezoneRules = new Map();
  for (const row of `GMT0|Africa/Abidjan,Africa/Accra,Africa/Bamako,Africa/Banjul,Africa/Bissau,Africa/Conakry,Africa/Dakar,Africa/Freetown,Africa/Lome,Africa/Monrovia,Africa/Nouakchott,Africa/Ouagadougou,Africa/Sao_Tome,Africa/Timbuktu,America/Danmarkshavn,Atlantic/Reykjavik,Atlantic/St_Helena,Etc/GMT,Etc/GMT+0,Etc/GMT-0,Etc/GMT0,Etc/Greenwich,GMT,Greenwich
EAT-3|Africa/Addis_Ababa,Africa/Asmara,Africa/Asmera,Africa/Dar_es_Salaam,Africa/Djibouti,Africa/Kampala,Africa/Mogadishu,Africa/Nairobi,Indian/Antananarivo,Indian/Comoro,Indian/Mayotte
CET-1|Africa/Algiers,Africa/Tunis
WAT-1|Africa/Bangui,Africa/Brazzaville,Africa/Douala,Africa/Kinshasa,Africa/Lagos,Africa/Libreville,Africa/Luanda,Africa/Malabo,Africa/Ndjamena,Africa/Niamey,Africa/Porto-Novo
CAT-2|Africa/Blantyre,Africa/Bujumbura,Africa/Gaborone,Africa/Harare,Africa/Juba,Africa/Khartoum,Africa/Kigali,Africa/Lubumbashi,Africa/Lusaka,Africa/Maputo,Africa/Windhoek
EET-2EEST,M4.5.5/0,M10.5.4/24|Africa/Cairo,Egypt
CET-1CEST,M3.5.0,M10.5.0/3|Africa/Ceuta,Arctic/Longyearbyen,Atlantic/Jan_Mayen,Europe/Amsterdam,Europe/Andorra,Europe/Belgrade,Europe/Berlin,Europe/Bratislava,Europe/Brussels,Europe/Budapest,Europe/Busingen,Europe/Copenhagen,Europe/Gibraltar,Europe/Ljubljana,Europe/Madrid,Europe/Malta,Europe/Monaco,Europe/Oslo,Europe/Paris,Europe/Podgorica,Europe/Prague,Europe/Rome,Europe/San_Marino,Europe/Sarajevo,Europe/Skopje,Europe/Stockholm,Europe/Tirane,Europe/Vaduz,Europe/Vatican,Europe/Vienna,Europe/Warsaw,Europe/Zagreb,Europe/Zurich,CET,MET,Poland
SAST-2|Africa/Johannesburg,Africa/Maseru,Africa/Mbabane
EET-2|Africa/Tripoli,Europe/Kaliningrad,Libya
HST10HDT,M3.2.0,M11.1.0|America/Adak,America/Atka,US/Aleutian
AKST9AKDT,M3.2.0,M11.1.0|America/Anchorage,America/Juneau,America/Metlakatla,America/Nome,America/Sitka,America/Yakutat,US/Alaska
AST4|America/Anguilla,America/Antigua,America/Aruba,America/Barbados,America/Blanc-Sablon,America/Curacao,America/Dominica,America/Grenada,America/Guadeloupe,America/Kralendijk,America/Lower_Princes,America/Marigot,America/Martinique,America/Montserrat,America/Port_of_Spain,America/Puerto_Rico,America/Santo_Domingo,America/St_Barthelemy,America/St_Kitts,America/St_Lucia,America/St_Thomas,America/St_Vincent,America/Tortola,America/Virgin
STD3|America/Araguaina,America/Argentina/Buenos_Aires,America/Argentina/Catamarca,America/Argentina/Cordoba,America/Argentina/Jujuy,America/Argentina/La_Rioja,America/Argentina/Mendoza,America/Argentina/Rio_Gallegos,America/Argentina/Salta,America/Argentina/San_Juan,America/Argentina/San_Luis,America/Argentina/Tucuman,America/Argentina/Ushuaia,America/Asuncion,America/Bahia,America/Belem,America/Cayenne,America/Coyhaique,America/Fortaleza,America/Maceio,America/Montevideo,America/Paramaribo,America/Punta_Arenas,America/Recife,America/Santarem,America/Sao_Paulo,Antarctica/Palmer,Antarctica/Rothera,Atlantic/Stanley,America/Buenos_Aires,America/Catamarca,America/Cordoba,America/Jujuy,America/Mendoza,Brazil/East
EST5|America/Atikokan,America/Cancun,America/Cayman,America/Coral_Harbour,America/Jamaica,America/Panama,Jamaica,EST
CST6|America/Bahia_Banderas,America/Belize,America/Chihuahua,America/Costa_Rica,America/El_Salvador,America/Guatemala,America/Managua,America/Merida,America/Mexico_City,America/Monterrey,America/Regina,America/Swift_Current,America/Tegucigalpa,Mexico/General,Canada/Saskatchewan
STD4|America/Boa_Vista,America/Campo_Grande,America/Caracas,America/Cuiaba,America/Guyana,America/La_Paz,America/Manaus,America/Porto_Velho,Brazil/West
STD5|America/Bogota,America/Eirunepe,America/Guayaquil,America/Lima,America/Porto_Acre,America/Rio_Branco,Brazil/Acre
MST7MDT,M3.2.0,M11.1.0|America/Boise,America/Cambridge_Bay,America/Ciudad_Juarez,America/Denver,America/Edmonton,America/Inuvik,America/Shiprock,America/Yellowknife,US/Mountain,Canada/Mountain,MST7MDT,Navajo
CST6CDT,M3.2.0,M11.1.0|America/Chicago,America/Indiana/Knox,America/Indiana/Tell_City,America/Matamoros,America/Menominee,America/North_Dakota/Beulah,America/North_Dakota/Center,America/North_Dakota/New_Salem,America/Ojinaga,America/Rainy_River,America/Rankin_Inlet,America/Resolute,America/Winnipeg,US/Central,Canada/Central,CST6CDT,US/Indiana-Starke,America/Knox_IN
MST7|America/Creston,America/Dawson,America/Dawson_Creek,America/Fort_Nelson,America/Hermosillo,America/Mazatlan,America/Phoenix,America/Whitehorse,US/Arizona,MST,Canada/Yukon,Mexico/BajaSur
EST5EDT,M3.2.0,M11.1.0|America/Detroit,America/Grand_Turk,America/Indiana/Indianapolis,America/Indiana/Marengo,America/Indiana/Petersburg,America/Indiana/Vevay,America/Indiana/Vincennes,America/Indiana/Winamac,America/Iqaluit,America/Kentucky/Louisville,America/Kentucky/Monticello,America/Montreal,America/Nassau,America/New_York,America/Nipigon,America/Pangnirtung,America/Port-au-Prince,America/Thunder_Bay,America/Toronto,America/Indianapolis,America/Louisville,US/Eastern,Canada/Eastern,US/Michigan,US/East-Indiana,EST5EDT
PST8PDT,M3.2.0,M11.1.0|America/Ensenada,America/Los_Angeles,America/Santa_Isabel,America/Tijuana,America/Vancouver,US/Pacific,Canada/Pacific,PST8PDT,Mexico/BajaNorte
AST4ADT,M3.2.0,M11.1.0|America/Glace_Bay,America/Goose_Bay,America/Halifax,America/Moncton,America/Thule,Atlantic/Bermuda,Canada/Atlantic
CST5CDT,M3.2.0/0,M11.1.0/1|America/Havana,Cuba
STD3DST,M3.2.0,M11.1.0|America/Miquelon
STD2|America/Noronha,Atlantic/South_Georgia,Brazil/DeNoronha
STD2DST,M3.5.0/-1,M10.5.0/0|America/Nuuk,America/Godthab,America/Scoresbysund
STD4DST,M9.1.6/24,M4.1.6/24|America/Santiago,Chile/Continental
NST3:30NDT,M3.2.0,M11.1.0|America/St_Johns,Canada/Newfoundland
STD-8|Antarctica/Casey,Asia/Brunei,Asia/Irkutsk,Asia/Kuala_Lumpur,Asia/Kuching,Asia/Singapore,Asia/Ulaanbaatar,Asia/Ulan_Bator,Singapore
STD-7|Antarctica/Davis,Asia/Bangkok,Asia/Barnaul,Asia/Ho_Chi_Minh,Asia/Saigon,Asia/Hovd,Asia/Krasnoyarsk,Asia/Novokuznetsk,Asia/Novosibirsk,Asia/Phnom_Penh,Asia/Tomsk,Asia/Vientiane,Indian/Christmas
STD-10|Antarctica/DumontDUrville,Asia/Ust-Nera,Asia/Vladivostok,Pacific/Chuuk,Pacific/Truk,Pacific/Port_Moresby,Pacific/Yap
AEST-10AEDT,M10.1.0,M4.1.0/3|Antarctica/Macquarie,Australia/Canberra,Australia/Currie,Australia/Hobart,Australia/Melbourne,Australia/Sydney,Australia/ACT,Australia/NSW,Australia/Tasmania,Australia/Victoria
STD-5|Antarctica/Mawson,Antarctica/Vostok,Asia/Almaty,Asia/Aqtau,Asia/Aqtobe,Asia/Ashgabat,Asia/Ashkhabad,Asia/Atyrau,Asia/Dushanbe,Asia/Oral,Asia/Qostanay,Asia/Qyzylorda,Asia/Samarkand,Asia/Tashkent,Asia/Yekaterinburg,Indian/Kerguelen,Indian/Maldives
NZST-12NZDT,M9.5.0,M4.1.0/3|Antarctica/McMurdo,Pacific/Auckland,NZ,Antarctica/South_Pole
STD-3|Antarctica/Syowa,Asia/Aden,Asia/Amman,Asia/Baghdad,Asia/Bahrain,Asia/Damascus,Asia/Istanbul,Asia/Kuwait,Asia/Qatar,Asia/Riyadh,Europe/Istanbul,Europe/Minsk,Turkey
STD0DST-2,M3.5.0/1,M10.5.0/3|Antarctica/Troll
STD-12|Asia/Anadyr,Asia/Kamchatka,Pacific/Fiji,Pacific/Funafuti,Pacific/Kwajalein,Pacific/Majuro,Pacific/Nauru,Pacific/Tarawa,Pacific/Wake,Pacific/Wallis,Kwajalein
STD-4|Asia/Baku,Asia/Dubai,Asia/Muscat,Asia/Tbilisi,Asia/Yerevan,Europe/Astrakhan,Europe/Samara,Europe/Saratov,Europe/Ulyanovsk,Indian/Mahe,Indian/Mauritius,Indian/Reunion
EET-2EEST,M3.5.0/0,M10.5.0/0|Asia/Beirut
STD-6|Asia/Bishkek,Asia/Dhaka,Asia/Dacca,Asia/Kashgar,Asia/Omsk,Asia/Thimphu,Asia/Thimbu,Asia/Urumqi,Indian/Chagos
STD-9|Asia/Chita,Asia/Dili,Asia/Khandyga,Asia/Yakutsk,Pacific/Palau
CST-8|Asia/Chongqing,Asia/Chungking,Asia/Harbin,Asia/Macau,Asia/Macao,Asia/Shanghai,Asia/Taipei,PRC,ROC
STD-5:30|Asia/Colombo
EET-2EEST,M3.5.0/3,M10.5.0/4|Asia/Famagusta,Asia/Nicosia,Europe/Athens,Europe/Bucharest,Europe/Helsinki,Europe/Kyiv,Europe/Kiev,Europe/Uzhgorod,Europe/Zaporozhye,Europe/Mariehamn,Europe/Nicosia,Europe/Riga,Europe/Sofia,Europe/Tallinn,Europe/Vilnius,EET
HKT-8|Asia/Hong_Kong,Hongkong
WIB-7|Asia/Jakarta,Asia/Pontianak
WIT-9|Asia/Jayapura
IST-2IDT,M3.4.4/26,M10.5.0|Asia/Jerusalem,Asia/Tel_Aviv,Israel
STD-4:30|Asia/Kabul
PKT-5|Asia/Karachi
STD-5:45|Asia/Kathmandu,Asia/Katmandu
IST-5:30|Asia/Kolkata,Asia/Calcutta
STD-11|Asia/Magadan,Asia/Sakhalin,Asia/Srednekolymsk,Pacific/Bougainville,Pacific/Efate,Pacific/Guadalcanal,Pacific/Kosrae,Pacific/Noumea,Pacific/Pohnpei,Pacific/Ponape
WITA-8|Asia/Makassar,Asia/Ujung_Pandang
PST-8|Asia/Manila
KST-9|Asia/Pyongyang,Asia/Seoul,ROK
STD-3:30|Asia/Tehran,Iran
JST-9|Asia/Tokyo,Japan
STD-6:30|Asia/Yangon,Asia/Rangoon,Indian/Cocos
STD1DST,M3.5.0/0,M10.5.0/1|Atlantic/Azores
WET0WEST,M3.5.0/1,M10.5.0|Atlantic/Canary,Atlantic/Faroe,Atlantic/Faeroe,Atlantic/Madeira,Europe/Lisbon,Portugal,WET
STD1|Atlantic/Cape_Verde
ACST-9:30ACDT,M10.1.0,M4.1.0/3|Australia/Adelaide,Australia/Broken_Hill,Australia/Yancowinna,Australia/South
AEST-10|Australia/Brisbane,Australia/Lindeman,Australia/Queensland
ACST-9:30|Australia/Darwin,Australia/North
STD-8:45|Australia/Eucla
STD-10:30DST-11,M10.1.0,M4.1.0|Australia/Lord_Howe,Australia/LHI
AWST-8|Australia/Perth,Australia/West
STD10|Pacific/Rarotonga,Pacific/Tahiti
STD11|Pacific/Niue
STD6|Pacific/Galapagos
STD8|Pacific/Pitcairn
STD9|Pacific/Gambier
STD-13|Pacific/Apia,Pacific/Fakaofo,Pacific/Kanton,Pacific/Enderbury,Pacific/Tongatapu
STD-14|Pacific/Kiritimati
UTC0|Etc/UCT,Etc/UTC,Etc/Universal,Etc/Zulu,UTC,UCT,Universal,Zulu
GMT0BST,M3.5.0/1,M10.5.0/2|Europe/Belfast,Europe/Guernsey,Europe/Isle_of_Man,Europe/Jersey,Europe/London,GB,GB-Eire
EET-2EEST,M3.5.0,M10.5.0/3|Europe/Chisinau,Europe/Tiraspol
GMT0IST,M3.5.0/1,M10.5.0/2|Europe/Dublin,Eire
MSK-3|Europe/Kirov,Europe/Moscow,Europe/Simferopol,Europe/Volgograd,W-SU
STD-12:45DST-13:45,M9.5.0/2:45,M4.1.0/3:45|Pacific/Chatham,NZ-CHAT
STD6DST,M9.1.6/22,M4.1.6/22|Pacific/Easter,Chile/EasterIsland
ChST-10|Pacific/Guam,Pacific/Saipan
HST10|Pacific/Honolulu,Pacific/Johnston,US/Hawaii,HST
STD9:30|Pacific/Marquesas
SST11|Pacific/Midway,Pacific/Pago_Pago,Pacific/Samoa,US/Samoa
STD-11DST,M10.1.0,M4.1.0/3|Pacific/Norfolk`.split("\n")) {
    const [rule, names] = row.split("|");
    for (const name of names.split(",")) timezoneRules.set(name, rule);
  }
  function browserTimezone() {
    try {
      const name = Intl.DateTimeFormat().resolvedOptions().timeZone;
      const fixed = /^Etc\/GMT([+-])(\d{1,2})$/.exec(name || "");
      const rule = timezoneRules.get(name) || (fixed && "STD" + fixed[1] + fixed[2]);
      return {name, rule: rule || ""};
    } catch (_) { return {name:"", rule:""}; }
  }
